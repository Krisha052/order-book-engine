// obprobe: runs an experiment schedule against obexchange and records every
// message it sends and receives. See DESIGN.md section 8.
//
//   obprobe --experiment baseline --order-port P --md-port Q --out DIR [options]
//
// Threads: the main thread connects and logs on, then a sender thread walks
// the schedule (spinning until each planned time) and a receiver thread spins
// on poll(0) over every socket. Each thread writes only its own record
// buffer; buffers are merged and written as CSV after the run.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <chrono>
#include <cinttypes>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

#include "exchange/clock.hpp"
#include "exchange/protocol.hpp"
#include "probe/records.hpp"
#include "probe/schedule.hpp"

using namespace obx;
using namespace probe;

namespace {

struct Options {
  std::string experiment = "baseline";
  std::string host = "127.0.0.1";
  std::uint16_t order_port = 0, md_port = 0;
  std::string out;
  std::string run_id;
  E0Params e0;        // E0; also the shared fields (seed, sessions, cancel offset, prices) for pairs
  PairsParams pairs;  // --experiment pairs
  std::uint32_t session_id_base = 101;
  std::int64_t start_delay_ms = 100;
  std::int64_t drain_timeout_ms = 3000;
  int sender_cpu = -1, receiver_cpu = -1;
  // How the sender waits for each planned time (investigation of CPU
  // contention): "spin" busy-waits the whole gap (default); "sleep" sleeps
  // until 300 us before the target and spins only the last stretch, so the
  // sender is off-CPU most of the time.
  std::string sender_wait = "spin";
  // How the receiver waits for data: "poll" calls poll(0) over all sockets each
  // pass; "spin" calls recv(MSG_DONTWAIT) on each socket directly.
  std::string recv_mode = "poll";
  // A NewOrder whose planned time passed more than this is skipped (with its
  // cancel) instead of being sent late; 0 = never skip.
  double skip_late_us = 10.0;
};

struct SkipRec {
  std::uint32_t trial = 0;
  std::uint16_t session = 0;
  std::int64_t planned_ns = 0;  // absolute steady ns
  std::int64_t t_decide_ns = 0;
};

[[noreturn]] void usage(const char* msg) {
  if (msg) std::fprintf(stderr, "obprobe: %s\n", msg);
  std::fprintf(stderr,
               "usage: obprobe --experiment baseline|pairs --order-port P --md-port Q --out DIR\n"
               "  [--run-id ID] [--host 127.0.0.1] [--seed 1] [--trials 20000] [--mean-gap-us 2000]\n"
               "  [--cancel-offset-us 200] [--sessions 4] [--warmup 500] [--price-lo 1000] [--price-hi 1999]\n"
               "  [--session-id-base 101] [--drain-timeout-ms 3000] [--sender-cpu N] [--receiver-cpu N]\n"
               "  [--sender-wait spin|sleep] [--recv-mode poll|spin] [--skip-late-us 10 (0 = never skip)]\n"
               "  pairs: [--pairs-per-delta 200] [--deltas 20] [--delta-lo-us 1] [--delta-hi-us 4000]\n"
               "         [--pair-gap-us 5000] [--warmup-pairs 50]\n");
  std::exit(2);
}

Options parse(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (i + 1 >= argc) usage(("missing value for " + a).c_str());
    const char* v = argv[++i];
    auto num = [&] { return std::strtoll(v, nullptr, 10); };
    if (a == "--experiment") o.experiment = v;
    else if (a == "--host") o.host = v;
    else if (a == "--order-port") o.order_port = static_cast<std::uint16_t>(num());
    else if (a == "--md-port") o.md_port = static_cast<std::uint16_t>(num());
    else if (a == "--out") o.out = v;
    else if (a == "--run-id") o.run_id = v;
    else if (a == "--seed") o.e0.seed = std::strtoull(v, nullptr, 10);
    else if (a == "--trials") o.e0.trials = static_cast<std::uint32_t>(num());
    else if (a == "--mean-gap-us") o.e0.mean_gap_us = std::strtod(v, nullptr);
    else if (a == "--cancel-offset-us") o.e0.cancel_offset_us = std::strtod(v, nullptr);
    else if (a == "--sessions") o.e0.sessions = static_cast<std::uint16_t>(num());
    else if (a == "--warmup") o.e0.warmup = static_cast<std::uint32_t>(num());
    else if (a == "--price-lo") o.e0.price_lo = num();
    else if (a == "--price-hi") o.e0.price_hi = num();
    else if (a == "--session-id-base") o.session_id_base = static_cast<std::uint32_t>(num());
    else if (a == "--drain-timeout-ms") o.drain_timeout_ms = num();
    else if (a == "--sender-cpu") o.sender_cpu = static_cast<int>(num());
    else if (a == "--receiver-cpu") o.receiver_cpu = static_cast<int>(num());
    else if (a == "--sender-wait") o.sender_wait = v;
    else if (a == "--recv-mode") o.recv_mode = v;
    else if (a == "--skip-late-us") o.skip_late_us = std::strtod(v, nullptr);
    else if (a == "--pairs-per-delta") o.pairs.pairs_per_delta = static_cast<std::uint32_t>(num());
    else if (a == "--deltas") o.pairs.deltas = static_cast<std::uint32_t>(num());
    else if (a == "--delta-lo-us") o.pairs.delta_lo_us = std::strtod(v, nullptr);
    else if (a == "--delta-hi-us") o.pairs.delta_hi_us = std::strtod(v, nullptr);
    else if (a == "--pair-gap-us") o.pairs.pair_gap_us = std::strtod(v, nullptr);
    else if (a == "--warmup-pairs") o.pairs.warmup_pairs = static_cast<std::uint32_t>(num());
    else usage(("unknown option " + a).c_str());
  }
  if (o.experiment != "baseline" && o.experiment != "pairs") usage("--experiment must be baseline or pairs");
  if (!o.order_port || !o.md_port || o.out.empty()) usage("--order-port, --md-port and --out are required");
  if (const std::string e = validate(o.e0); !e.empty()) usage(e.c_str());
  o.pairs.seed = o.e0.seed;
  o.pairs.sessions = o.e0.sessions;
  o.pairs.cancel_offset_us = o.e0.cancel_offset_us;
  o.pairs.price_lo = o.e0.price_lo;
  o.pairs.price_hi = o.e0.price_hi;
  if (o.experiment == "pairs")
    if (const std::string e = validate(o.pairs); !e.empty()) usage(e.c_str());
  if (o.sender_wait != "spin" && o.sender_wait != "sleep") usage("--sender-wait must be spin or sleep");
  if (o.recv_mode != "spin" && o.recv_mode != "poll") usage("--recv-mode must be spin or poll");
  if (o.run_id.empty()) o.run_id = std::filesystem::path(o.out).filename().string();
  return o;
}

void tune_thread(int cpu) {
#if defined(__APPLE__)
  (void)cpu;  // no affinity API on macOS; ask for a performance core
  pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
#elif defined(__linux__)
  if (cpu >= 0) {
    cpu_set_t set;
    CPU_ZERO(&set);
    CPU_SET(cpu, &set);
    pthread_setaffinity_np(pthread_self(), sizeof(set), &set);
  }
#else
  (void)cpu;
#endif
}

ClockRec sample_clock() {
  ClockRec c;
  c.steady_before = steady_ns();
  c.utc = utc_ns();
  c.steady_after = steady_ns();
  return c;
}

struct Session {
  int fd = -1;
  std::uint32_t session_id = 0;
  std::uint64_t seq = 0;  // last client_seq sent (sender thread only)
  FrameReader reader;     // receiver thread only
  bool open = true;       // receiver thread only
};

// Shared state between threads (everything else is owned by one thread).
struct Shared {
  std::atomic<std::uint64_t> responses{0};  // Ack/CancelAck/Reject/Fill received
  std::atomic<std::uint32_t> closed{0};     // sessions the exchange has closed
  std::atomic<bool> stop{false};
  std::atomic<bool> receiver_error{false};
};

int connect_tcp(const Options& o) {
  const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(o.order_port);
  if (inet_pton(AF_INET, o.host.c_str(), &a.sin_addr) != 1) usage("bad --host");
  if (::connect(fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
    std::perror("obprobe: connect");
    std::exit(1);
  }
  const int one = 1;
  setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#if defined(SO_NOSIGPIPE)
  setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
  return fd;
}

int send_flags() {
#if defined(MSG_NOSIGNAL)
  return MSG_NOSIGNAL;
#else
  return 0;
#endif
}

bool send_all(int fd, const std::uint8_t* p, std::size_t n) {
  while (n > 0) {
    const ssize_t w = ::send(fd, p, n, send_flags());
    if (w <= 0) return false;
    p += w;
    n -= static_cast<std::size_t>(w);
  }
  return true;
}

class Probe {
 public:
  explicit Probe(const Options& o)
      : opt_(o),
        schedule_(o.experiment == "pairs" ? make_pairs_schedule(o.pairs) : make_e0_schedule(o.e0)),
        sends_(schedule_.size() + 4 * o.e0.sessions + 16),
        recvs_(4 * schedule_.size() + 4 * o.e0.sessions + 1024),
        md_(4 * schedule_.size() + 1024),
        clock_(static_cast<std::size_t>(schedule_.back().planned_ns / 100'000'000) + 64) {
    std::uint32_t max_trial = 0;
    for (const Action& a : schedule_) max_trial = std::max(max_trial, a.trial);
    skipped_.assign(max_trial + 1, 0);
    skips_.reserve(max_trial + 1);
  }

  int run();

 private:
  void logon_all();
  void sender_main();
  void receiver_main();
  void record_recv(std::uint16_t s, const ExchangeMsg& m, std::int64_t t, std::uint64_t read_id);
  bool write_outputs(const std::string& status);

  Options opt_;
  std::vector<Action> schedule_;
  std::vector<Session> sessions_;
  int md_fd_ = -1;
  Shared sh_;
  RunInfo info_;
  RecordBuffer<SendRec> sends_;  // main thread (logon), then sender thread
  RecordBuffer<RecvRec> recvs_;  // main thread (logon), then receiver thread
  RecordBuffer<MdRec> md_;       // receiver thread
  RecordBuffer<ClockRec> clock_; // sender thread
  std::vector<SkipRec> skips_;    // sender thread (reserved up front)
  std::vector<char> skipped_;     // sender thread: per trial, order was skipped
  std::uint64_t sent_msgs_ = 0;   // sender thread: NewOrders and Cancels actually sent
  std::uint64_t read_id_ = 0;    // receiver thread
  std::uint64_t md_packets_ = 0, md_heartbeats_ = 0, md_gaps_ = 0, next_feed_seq_ = 0;
  std::uint64_t unexpected_ = 0;  // Reject/Fill counts, for the summary
  std::uint64_t send_failures_ = 0;
  bool drained_ = false;
  std::int64_t drain_ns_ = 0;
};

void Probe::logon_all() {
  for (std::uint16_t i = 0; i < opt_.e0.sessions; ++i) {
    Session s;
    s.fd = connect_tcp(opt_);
    s.session_id = opt_.session_id_base + i;
    sessions_.push_back(std::move(s));
  }
  for (std::uint16_t i = 0; i < sessions_.size(); ++i) {
    Session& s = sessions_[i];
    std::uint8_t buf[kMaxMessageSize];
    const std::size_t n = encode(ClientMsg{Logon{s.session_id}}, buf);
    SendRec r;
    r.session = i;
    r.msg_type = 'L';
    r.t_pre = steady_ns();
    if (!send_all(s.fd, buf, n)) usage("logon send failed");
    r.t_post = steady_ns();
    sends_.push(r);
    // Wait (blocking) for the LogonResponse.
    for (;;) {
      ExchangeMsg m;
      const DecodeError e = s.reader.next_exchange(m);
      if (e == DecodeError::None) {
        const auto* g = std::get_if<LogonResponse>(&m);
        if (!g || g->status != logon_status::kOk) {
          std::fprintf(stderr, "obprobe: logon of session %u refused\n", s.session_id);
          std::exit(1);
        }
        record_recv(i, m, steady_ns(), ++read_id_);
        break;
      }
      if (e != DecodeError::NeedMore) usage("bad logon response");
      pollfd p{s.fd, POLLIN, 0};
      if (poll(&p, 1, 5000) <= 0) usage("timed out waiting for logon response");
      const ssize_t got = ::recv(s.fd, s.reader.prepare(4096), 4096, 0);
      if (got <= 0) usage("connection closed during logon");
      s.reader.commit(static_cast<std::size_t>(got));
    }
  }
  // Market data: subscribe from an ephemeral UDP port.
  md_fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
  const int rcv = 4 << 20;
  setsockopt(md_fd_, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
  sockaddr_in local{};
  local.sin_family = AF_INET;
  inet_pton(AF_INET, opt_.host.c_str(), &local.sin_addr);
  ::bind(md_fd_, reinterpret_cast<sockaddr*>(&local), sizeof(local));
  sockaddr_in ex{};
  ex.sin_family = AF_INET;
  ex.sin_port = htons(opt_.md_port);
  inet_pton(AF_INET, opt_.host.c_str(), &ex.sin_addr);
  std::uint8_t sub[kSubscribeSize];
  encode_subscription(kSubscribe, sub);
  sendto(md_fd_, sub, sizeof(sub), 0, reinterpret_cast<sockaddr*>(&ex), sizeof(ex));
}

void Probe::record_recv(std::uint16_t s, const ExchangeMsg& m, std::int64_t t, std::uint64_t read_id) {
  RecvRec r;
  r.t_recv = t;
  r.read_id = read_id;
  r.session = s;
  r.msg = m;
  recvs_.push(r);
  if (!std::holds_alternative<LogonResponse>(m)) {
    if (std::holds_alternative<Reject>(m) || std::holds_alternative<Fill>(m)) ++unexpected_;
    sh_.responses.fetch_add(1, std::memory_order_release);
  }
}

void Probe::receiver_main() {
  tune_thread(opt_.receiver_cpu);
  std::vector<pollfd> pfds;
  for (const Session& s : sessions_) pfds.push_back({s.fd, POLLIN, 0});
  pfds.push_back({md_fd_, POLLIN, 0});
  std::uint8_t dgram[2048];
  std::vector<MdMsg> mdmsgs;
  const bool spin = opt_.recv_mode == "spin";
  while (!sh_.stop.load(std::memory_order_acquire)) {
    if (spin) {
      // No poll(): try every open socket; recv(MSG_DONTWAIT) returns EAGAIN when empty.
      for (pollfd& p : pfds) p.revents = p.fd >= 0 ? POLLIN : 0;
    } else if (::poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 0) <= 0) {
      cpu_relax();
      continue;
    }
    for (std::uint16_t i = 0; i < sessions_.size(); ++i) {
      pollfd& p = pfds[i];
      if (p.fd < 0 || !(p.revents & (POLLIN | POLLHUP | POLLERR))) continue;
      Session& s = sessions_[i];
      const ssize_t n = ::recv(s.fd, s.reader.prepare(65536), 65536, MSG_DONTWAIT);
      const std::int64_t t = steady_ns();
      if (n <= 0) {
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        s.open = false;
        p.fd = -1;  // poll ignores negative fds
        sh_.closed.fetch_add(1, std::memory_order_release);
        continue;
      }
      s.reader.commit(static_cast<std::size_t>(n));
      const std::uint64_t rid = ++read_id_;
      ExchangeMsg m;
      DecodeError e;
      while ((e = s.reader.next_exchange(m)) == DecodeError::None) record_recv(i, m, t, rid);
      if (e != DecodeError::NeedMore) {
        std::fprintf(stderr, "obprobe: decode error on session %u: %s\n", s.session_id, to_string(e));
        sh_.receiver_error.store(true);
        p.fd = -1;
      }
    }
    pollfd& mp = pfds.back();
    if (mp.revents & POLLIN) {
      for (;;) {
        const ssize_t n = ::recv(md_fd_, dgram, sizeof(dgram), MSG_DONTWAIT);
        if (n <= 0) break;
        const std::int64_t t = steady_ns();
        const std::uint64_t rid = ++read_id_;
        MdPacketHeader h;
        if (!parse_md_packet(dgram, static_cast<std::size_t>(n), h, mdmsgs)) {
          std::fprintf(stderr, "obprobe: malformed market data packet\n");
          sh_.receiver_error.store(true);
          continue;
        }
        if (h.count == 0) {
          ++md_heartbeats_;
          MdRec r;
          r.t_recv = t;
          r.read_id = rid;
          r.feed_seq = h.feed_seq;
          r.heartbeat = true;
          md_.push(r);
          continue;
        }
        ++md_packets_;
        if (next_feed_seq_ != 0 && h.feed_seq != next_feed_seq_) ++md_gaps_;
        next_feed_seq_ = h.feed_seq + h.count;
        for (std::size_t k = 0; k < mdmsgs.size(); ++k) {
          MdRec r;
          r.t_recv = t;
          r.read_id = rid;
          r.feed_seq = h.feed_seq + k;
          r.msg = mdmsgs[k];
          md_.push(r);
        }
      }
    }
  }
}

void Probe::sender_main() {
  tune_thread(opt_.sender_cpu);
  const std::int64_t t0 = info_.t0;
  clock_.push(sample_clock());
  std::int64_t next_clock = t0 + 100'000'000;
  std::uint8_t buf[kMaxMessageSize];
  const bool sleep_wait = opt_.sender_wait == "sleep";
  const auto skip_ns = static_cast<std::int64_t>(opt_.skip_late_us * 1000.0);
  for (const Action& a : schedule_) {
    const std::int64_t target = t0 + a.planned_ns;
    if (sleep_wait) {
      const std::int64_t ahead = target - steady_ns() - 300'000;
      if (ahead > 0) std::this_thread::sleep_for(std::chrono::nanoseconds(ahead));
    }
    std::int64_t now;
    for (;;) {
      now = steady_ns();
      if (now >= target) break;
      // Clock samples only when the next send is far away (> 200 us).
      if (now >= next_clock && target - now > 200'000) {
        clock_.push(sample_clock());
        next_clock += 100'000'000;
      }
      cpu_relax();
    }
    if (a.action == 'O' && skip_ns > 0 && now - target > skip_ns) {
      skipped_[a.trial] = 1;  // overdue: skip it (and later its cancel) rather than send a burst
      skips_.push_back({a.trial, a.session, target, now});
      continue;
    }
    if (a.action == 'X' && skipped_[a.trial]) continue;
    ++sent_msgs_;
    Session& s = sessions_[a.session];
    SendRec r;
    r.planned_ns = target;
    r.trial = static_cast<std::int32_t>(a.trial);
    r.session = a.session;
    r.msg_type = a.action;
    r.client_seq = ++s.seq;
    r.client_order_id = a.client_order_id;
    std::size_t n;
    if (a.action == 'O') {
      r.price = a.price;
      r.qty = a.qty;
      n = encode(ClientMsg{NewOrder{r.client_seq, a.client_order_id, a.price, a.qty, a.side, ord_type::kLimit,
                                    tif::kGTC}},
                 buf);
    } else {
      n = encode(ClientMsg{Cancel{r.client_seq, a.client_order_id}}, buf);
    }
    r.t_pre = steady_ns();
    const bool ok = send_all(s.fd, buf, n);
    r.t_post = steady_ns();
    if (!ok) ++send_failures_;
    sends_.push(r);
  }
  // Every NewOrder and Cancel sent gets exactly one response.
  const std::uint64_t expected = sent_msgs_;
  const std::int64_t drain_start = steady_ns();
  const std::int64_t deadline = drain_start + opt_.drain_timeout_ms * 1'000'000;
  while (sh_.responses.load(std::memory_order_acquire) < expected && steady_ns() < deadline) cpu_relax();
  drained_ = sh_.responses.load(std::memory_order_acquire) >= expected;
  drain_ns_ = steady_ns() - drain_start;
  clock_.push(sample_clock());
  // Log out every session; the exchange closes each connection.
  for (std::uint16_t i = 0; i < sessions_.size(); ++i) {
    SendRec r;
    r.session = i;
    r.msg_type = 'Q';
    const std::size_t n = encode(ClientMsg{Logout{}}, buf);
    r.t_pre = steady_ns();
    send_all(sessions_[i].fd, buf, n);
    r.t_post = steady_ns();
    sends_.push(r);
  }
  const std::int64_t close_deadline = steady_ns() + 2'000'000'000;
  while (sh_.closed.load(std::memory_order_acquire) < sessions_.size() && steady_ns() < close_deadline) cpu_relax();
  // Let trailing market data arrive, then stop the receiver.
  const std::int64_t md_tail = steady_ns() + 50'000'000;
  while (steady_ns() < md_tail) cpu_relax();
  sh_.stop.store(true, std::memory_order_release);
}

std::string pct_ns(std::vector<std::int64_t> v) {
  if (v.empty()) return "n=0";
  std::sort(v.begin(), v.end());
  auto at = [&](double q) {
    // Nearest rank: smallest value with at least q of the samples at or below it.
    std::size_t k = static_cast<std::size_t>(std::ceil(q * static_cast<double>(v.size())));
    return v[std::min(v.size() - 1, k == 0 ? 0 : k - 1)];
  };
  char b[256];
  std::snprintf(b, sizeof(b),
                "n=%zu p50=%" PRId64 " p99=%" PRId64 " p99.9=%" PRId64 " max=%" PRId64, v.size(), at(0.5), at(0.99),
                at(0.999), v.back());
  return b;
}

bool Probe::write_outputs(const std::string& status) {
  namespace fs = std::filesystem;
  const fs::path dir(opt_.out);
  bool ok = write_orders_csv((dir / "orders.csv").string(), info_, schedule_, sends_.rows(), recvs_.rows());
  ok &= write_md_csv((dir / "md.csv").string(), md_.rows());
  ok &= write_schedule_csv((dir / "schedule.csv").string(), info_, schedule_);
  ok &= write_clock_csv((dir / "clock.csv").string(), clock_.rows());
  // Skipped NewOrders (their cancels were not sent either). Always written, possibly empty.
  if (std::FILE* f = std::fopen((dir / "skipped.csv").c_str(), "w")) {
    std::fprintf(f, "trial,session_id,planned_ns,t_decide_ns,lateness_ns\n");
    for (const SkipRec& k : skips_)
      std::fprintf(f, "%u,%u,%" PRId64 ",%" PRId64 ",%" PRId64 "\n", k.trial, info_.session_ids[k.session],
                   k.planned_ns, k.t_decide_ns, k.t_decide_ns - k.planned_ns);
    std::fclose(f);
  } else {
    ok = false;
  }

  std::vector<std::int64_t> late;
  for (const SendRec& r : sends_.rows())
    if (r.planned_ns) late.push_back(r.t_pre - r.planned_ns);

  if (std::FILE* f = std::fopen((dir / "probe_summary.txt").c_str(), "w")) {
    std::fprintf(f, "status=%s\n", status.c_str());
    std::fprintf(f, "scheduled_messages=%zu sent=%zu send_failures=%" PRIu64 " skipped_orders=%zu skip_late_us=%.1f\n",
                 schedule_.size(), sends_.rows().size(), send_failures_, skips_.size(), opt_.skip_late_us);
    std::fprintf(f, "responses=%" PRIu64 " expected=%zu rejects_or_fills=%" PRIu64 " drained=%d drain_ms=%.3f\n",
                 sh_.responses.load(), static_cast<std::size_t>(sent_msgs_), unexpected_, drained_ ? 1 : 0,
                 static_cast<double>(drain_ns_) / 1e6);
    std::fprintf(f, "md_packets=%" PRIu64 " md_heartbeats=%" PRIu64 " md_gaps=%" PRIu64 "\n", md_packets_,
                 md_heartbeats_, md_gaps_);
    std::fprintf(f, "buffer_overflow sends=%zu recvs=%zu md=%zu clock=%zu\n", sends_.overflow(),
                 recvs_.overflow(), md_.overflow(), clock_.overflow());
    std::fprintf(f, "sender_lateness_ns %s\n", pct_ns(late).c_str());
    std::fclose(f);
  } else {
    ok = false;
  }

  if (std::FILE* f = std::fopen((dir / "probe_meta.json").c_str(), "w")) {
    const E0Params& p = opt_.e0;
    const bool pairs = opt_.experiment == "pairs";
    const PairsParams& q = opt_.pairs;
    // trials = orders in the schedule (for pairs: two per pair); E0-only fields are null for pairs.
    const unsigned trials = pairs ? static_cast<unsigned>(schedule_.size() / 2) : p.trials;
    const unsigned warmup = pairs ? 2 * q.warmup_pairs : p.warmup;
    char e0_gap[32], pairs_json[320];
    std::snprintf(e0_gap, sizeof(e0_gap), pairs ? "null" : "%.3f", p.mean_gap_us);
    std::snprintf(pairs_json, sizeof(pairs_json),
                  pairs ? "{\"pairs_per_delta\": %u, \"deltas\": %u, \"delta_lo_us\": %.3f, \"delta_hi_us\": %.3f, "
                          "\"pair_gap_us\": %.3f, \"warmup_pairs\": %u}"
                        : "null",
                  q.pairs_per_delta, q.deltas, q.delta_lo_us, q.delta_hi_us, q.pair_gap_us, q.warmup_pairs);
    std::string sids;
    for (std::size_t i = 0; i < info_.session_ids.size(); ++i)
      sids += (i ? "," : "") + std::to_string(info_.session_ids[i]);
    std::fprintf(f,
                 "{\n  \"run_id\": \"%s\",\n  \"experiment\": \"%s\",\n  \"seed\": %" PRIu64
                 ",\n  \"trials\": %u,\n  \"mean_gap_us\": %s,\n  \"cancel_offset_us\": %.3f,\n"
                 "  \"sessions\": %u,\n  \"session_ids\": [%s],\n  \"warmup\": %u,\n  \"price_lo\": %" PRId64
                 ",\n  \"price_hi\": %" PRId64 ",\n  \"t0_steady_ns\": %" PRId64 ",\n  \"sender_wait\": \"%s\",\n  \"recv_mode\": \"%s\",\n  \"skip_late_us\": %.1f,\n  \"skipped_orders\": %zu,\n  \"pairs\": %s,\n  \"status\": \"%s\"\n}\n",
                 info_.run_id.c_str(), info_.experiment.c_str(), p.seed, trials, e0_gap,
                 p.cancel_offset_us, p.sessions, sids.c_str(), warmup, p.price_lo, p.price_hi, info_.t0,
                 opt_.sender_wait.c_str(), opt_.recv_mode.c_str(), opt_.skip_late_us, skips_.size(), pairs_json, status.c_str());
    std::fclose(f);
  } else {
    ok = false;
  }
  return ok;
}

int Probe::run() {
  std::filesystem::create_directories(opt_.out);
  logon_all();
  info_.run_id = opt_.run_id;
  info_.experiment = opt_.experiment;
  for (const Session& s : sessions_) info_.session_ids.push_back(s.session_id);
  info_.t0 = steady_ns() + opt_.start_delay_ms * 1'000'000;

  std::thread receiver([this] { receiver_main(); });
  std::thread sender([this] { sender_main(); });
  sender.join();
  receiver.join();
  for (Session& s : sessions_) ::close(s.fd);
  ::close(md_fd_);

  std::string status = "ok";
  if (!drained_) status = "missing_responses";
  if (send_failures_) status = "send_failures";
  if (sh_.receiver_error.load()) status = "receiver_error";
  if (sends_.overflow() || recvs_.overflow() || md_.overflow() || clock_.overflow()) status = "buffer_overflow";
  const bool wrote = write_outputs(status);
  std::printf("obprobe %s: %zu messages sent, %" PRIu64 " responses, %" PRIu64 " md packets -> %s\n",
              status.c_str(), sends_.rows().size(), sh_.responses.load(), md_packets_, opt_.out.c_str());
  return status == "ok" && wrote ? 0 : 1;
}

}  // namespace

int main(int argc, char** argv) {
  const Options o = parse(argc, argv);
  Probe p(o);
  return p.run();
}
