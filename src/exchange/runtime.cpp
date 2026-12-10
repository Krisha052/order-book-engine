#include "exchange/runtime.hpp"

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

#include "exchange/batcher.hpp"
#include "exchange/clock.hpp"
#include "exchange/protocol.hpp"
#include "exchange/spsc_ring.hpp"

#if defined(__APPLE__)
#include <pthread/qos.h>
#endif

namespace obx {

namespace {

#if defined(__linux__)
constexpr int kSendFlags = MSG_NOSIGNAL;
#else
constexpr int kSendFlags = 0;
#endif

// Largest number of messages one read() can yield: a 64 KiB read of the
// smallest message (Logout, 4 bytes). The I/O thread only reads a socket when
// the inbound ring has room for that many plus one control message, so a
// decoded message never has to be dropped.
constexpr std::size_t kReadChunk = 64 * 1024;
constexpr std::size_t kInboundReserve = kReadChunk / kLogoutSize + 1;

void set_nonblocking(int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL, 0) | O_NONBLOCK); }

void tune_thread(int cpu) {
#if defined(__APPLE__)
  (void)cpu;  // macOS has no affinity API; ask for a performance core instead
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

// Append-only table with capacity reserved up front. When full, further
// records are counted as dropped instead of reallocating mid-run.
template <class T>
struct TruthTable {
  std::vector<T> rows;
  std::size_t dropped = 0;
  void reserve(std::size_t n) { rows.reserve(n); }
  void push(const T& r) {
    if (rows.size() < rows.capacity()) rows.push_back(r);
    else ++dropped;
  }
};

// ---- truth log record types (internal; never read by the analysis)

// One row per framed inbound message, written by the I/O thread.
struct GwInRecord {
  std::uint64_t msg_id, conn_id, client_seq;
  std::int64_t t_gw_in;
  std::uint32_t session_id;
  std::uint8_t msg_type, outcome, reason;
};
enum GwOutcome : std::uint8_t { kForwarded, kGwRejected, kLogonOk, kLogonRefused, kLogoutForwarded };

// One row per message processed by the engine thread.
struct EngineRecord {
  std::uint64_t msg_id, conn_id, exchange_ts;
  std::int64_t t_gw_in, t_engine_start, t_engine_end;
  std::uint32_t inbound_depth;  // messages still waiting (ring, plus the rest of the batch) at start
  std::uint32_t n_out;
  std::uint8_t kind;
  std::int64_t t_dequeue;  // taken off the inbound ring (= t_engine_start when not batching)
  std::int64_t batch_id;   // -1 when not batching
};

// One row per micro-batch (behavior (a)), written by the engine thread.
struct BatchRecord {
  std::int64_t batch_id, window;
  std::int64_t boundary;      // steady ns: end of the window, when the batch became due
  std::int64_t t_start;       // steady ns: processing started
  std::uint64_t utc_start;    // UTC ns read at t_start (to relate boundaries to exchange_ts)
  std::int64_t t_end;         // steady ns: processing finished
  std::uint32_t n_msgs;
  bool overrun;               // finished after the next boundary
};

// One row per order-entry message written to a connection's buffer.
struct GwOutRecord {
  std::uint64_t msg_id, conn_id, exchange_seq, exchange_ts;
  std::int64_t t_gw_out;
  std::uint8_t msg_type;
};

// Engine thread waited for room in the outbound ring.
struct StallRecord {
  std::uint64_t msg_id;
  std::int64_t t_start, t_end;
};

// Rare events: order table growth, connection lifecycle, write overflow.
struct EventRecord {
  std::int64_t t;
  std::uint64_t conn_id, value;
  char kind;  // 'G' table grow, 'A' accept, 'C' close, 'O' write overflow, 'F' framing error
};

struct Conn {
  int fd = -1;
  bool open = false;
  bool logged_on = false;
  bool logout_pending = false;     // Logout forwarded; stop reading
  bool close_after_flush = false;  // close once the write buffer drains
  std::uint64_t conn_id = 0;
  std::uint32_t session_id = 0;
  std::uint64_t expected_seq = 1;
  std::uint64_t exchange_seq = 0;
  FrameReader reader;
  std::vector<std::uint8_t> wbuf;
  std::size_t woff = 0;
};

}  // namespace

struct Exchange::Impl {
  RuntimeConfig cfg;
  ExchangeCore core;
  SpscRing<InMsg> inbound;
  SpscRing<OutMsg> outbound;

  int listen_fd = -1;
  int md_fd = -1;
  std::uint16_t order_port = 0;
  std::uint16_t md_port = 0;

  // ---- I/O thread state
  std::vector<Conn> conns;
  std::unordered_set<std::uint32_t> active_sessions;
  std::uint64_t next_conn_id = 1;
  std::uint64_t next_msg_id = 1;
  bool pfds_dirty = true;           // poll-cached: connection set or interest changed
  std::uint64_t io_iterations = 0;  // I/O loop passes, for the mean loop period
  std::int64_t io_t_start = 0, io_t_end = 0;
  std::vector<sockaddr_in> subscribers;
  MdPacketBuilder md;
  bool md_open = false;
  std::uint64_t feed_seq = 1;
  std::int64_t last_md_send = 0;
  std::uint64_t dropped_to_dead_conn = 0;

  // ---- truth log (each table written by exactly one thread)
  TruthTable<GwInRecord> gw_in;       // I/O thread
  TruthTable<GwOutRecord> gw_out;     // I/O thread
  TruthTable<EventRecord> io_events;  // I/O thread
  TruthTable<EngineRecord> engine;    // engine thread
  TruthTable<StallRecord> stalls;     // engine thread
  TruthTable<EventRecord> eng_events; // engine thread
  TruthTable<BatchRecord> batches;    // engine thread (batching only)
  std::int64_t batch_origin = 0;      // engine thread: steady ns of window 0's start
  std::uint64_t batch_overruns = 0;   // engine thread
  std::uint64_t md_packets = 0, md_heartbeats = 0;

  explicit Impl(const RuntimeConfig& c)
      : cfg(c), core(c.core), inbound(c.ring_capacity), outbound(c.ring_capacity) {
    if (c.ring_capacity < 2 * kInboundReserve)
      throw std::invalid_argument("ring_capacity too small for one socket read");
    conns.resize(c.core.max_conns);
    gw_in.reserve(c.truth_capacity);
    gw_out.reserve(c.truth_capacity);
    engine.reserve(c.truth_capacity);
    stalls.reserve(c.truth_capacity);
    io_events.reserve(65536);
    eng_events.reserve(65536);
    if (c.hidden.batch_enabled) batches.reserve(c.truth_capacity);
    subscribers.reserve(16);
  }

  // ================================================================ I/O thread

  void io_loop(const std::atomic<bool>& stop) {
    tune_thread(cfg.io_cpu);
    std::vector<pollfd> pfds;
    std::vector<std::size_t> pfd_slot;
    pfds.reserve(conns.size() + 2);
    pfd_slot.reserve(conns.size() + 2);
    last_md_send = steady_ns();

    const int mode = cfg.io_mode == "spin" ? 2 : cfg.io_mode == "poll-cached" ? 1 : 0;
    bool last_can_read = true;
    io_t_start = steady_ns();
    while (!stop.load(std::memory_order_relaxed)) {
      ++io_iterations;
      const bool can_read = inbound.free_space() >= kInboundReserve;
      if (mode == 2) {
        if ((io_iterations & 1023) == 0) {
          accept_all();
          read_subscriptions();
        }
        if (can_read)
          for (std::size_t i = 0; i < conns.size(); ++i) {
            const Conn& c = conns[i];
            if (c.open && !c.logout_pending && !c.close_after_flush) read_conn(i);
          }
        after_reads();
        continue;
      }
      if (mode == 0 || pfds_dirty || can_read != last_can_read) {
        pfds.clear();
        pfd_slot.clear();
        pfds.push_back({listen_fd, POLLIN, 0});
        pfds.push_back({md_fd, POLLIN, 0});
        for (std::size_t i = 0; i < conns.size(); ++i) {
          const Conn& c = conns[i];
          if (!c.open) continue;
          short ev = 0;
          if (can_read && !c.logout_pending && !c.close_after_flush) ev |= POLLIN;
          // poll-cached leaves out POLLOUT: flush() is tried every iteration anyway.
          if (mode == 0 && c.woff < c.wbuf.size()) ev |= POLLOUT;
          pfds.push_back({c.fd, ev, 0});
          pfd_slot.push_back(i);
        }
        pfds_dirty = false;
        last_can_read = can_read;
      }

      if (poll(pfds.data(), static_cast<nfds_t>(pfds.size()), 0) > 0) {
        if (pfds[0].revents & POLLIN) accept_all();
        if (pfds[1].revents & POLLIN) read_subscriptions();
        for (std::size_t k = 2; k < pfds.size(); ++k) {
          Conn& c = conns[pfd_slot[k - 2]];
          if (!c.open) continue;
          if (pfds[k].revents & (POLLIN | POLLHUP | POLLERR)) read_conn(pfd_slot[k - 2]);
        }
      }
      after_reads();
    }
    io_t_end = steady_ns();
    for (std::size_t i = 0; i < conns.size(); ++i)
      if (conns[i].open) ::close(conns[i].fd);
  }

  void after_reads() {
    drain_outbound();
    for (std::size_t i = 0; i < conns.size(); ++i) {
      Conn& c = conns[i];
      if (!c.open) continue;
      if (c.woff < c.wbuf.size()) flush(i);
      if (c.open && c.close_after_flush && c.woff == c.wbuf.size()) close_conn(i);
    }
    heartbeat();
  }

  void accept_all() {
    for (;;) {
      const int fd = ::accept(listen_fd, nullptr, nullptr);
      if (fd < 0) return;
      std::size_t slot = conns.size();
      for (std::size_t i = 0; i < conns.size(); ++i)
        if (!conns[i].open) {
          slot = i;
          break;
        }
      if (slot == conns.size()) {  // no free slot
        ::close(fd);
        continue;
      }
      set_nonblocking(fd);
      const int one = 1;
      setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
#if defined(SO_NOSIGPIPE)
      setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof(one));
#endif
      Conn& c = conns[slot];
      c = Conn{};
      c.fd = fd;
      c.open = true;
      pfds_dirty = true;
      c.conn_id = next_conn_id++;
      c.wbuf.reserve(64 * 1024);
      io_events.push({steady_ns(), c.conn_id, slot, 'A'});
    }
  }

  void read_subscriptions() {
    std::uint8_t buf[64];
    for (;;) {
      sockaddr_in from{};
      socklen_t len = sizeof(from);
      const ssize_t n = recvfrom(md_fd, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &len);
      if (n < 0) return;
      if (n != static_cast<ssize_t>(kSubscribeSize) || buf[3] != kVersion) continue;
      auto same = [&](const sockaddr_in& s) {
        return s.sin_addr.s_addr == from.sin_addr.s_addr && s.sin_port == from.sin_port;
      };
      auto it = std::find_if(subscribers.begin(), subscribers.end(), same);
      if (buf[2] == kSubscribe && it == subscribers.end() && subscribers.size() < 16)
        subscribers.push_back(from);
      else if (buf[2] == kUnsubscribe && it != subscribers.end())
        subscribers.erase(it);
    }
  }

  void read_conn(std::size_t slot) {
    Conn& c = conns[slot];
    const ssize_t n = ::recv(c.fd, c.reader.prepare(kReadChunk), kReadChunk, 0);
    const std::int64_t t = steady_ns();
    if (n == 0 || (n < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
      peer_closed(slot);
      return;
    }
    if (n < 0) return;
    c.reader.commit(static_cast<std::size_t>(n));
    ClientMsg msg;
    for (;;) {
      const DecodeError e = c.reader.next_client(msg);
      if (e == DecodeError::NeedMore) break;
      if (e != DecodeError::None) {
        io_events.push({t, c.conn_id, static_cast<std::uint64_t>(e), 'F'});
        peer_closed(slot);  // framing lost: PROTOCOL.md section 3
        return;
      }
      on_client_msg(slot, msg, t);
      if (!c.open || c.logout_pending || c.close_after_flush) break;
    }
  }

  void on_client_msg(std::size_t slot, const ClientMsg& msg, std::int64_t t) {
    Conn& c = conns[slot];
    const std::uint64_t msg_id = next_msg_id++;
    GwInRecord rec{msg_id, c.conn_id, 0, t, c.session_id, 0, kForwarded, 0};

    if (const Logon* l = std::get_if<Logon>(&msg)) {
      rec.msg_type = kLogon;
      if (c.logged_on) {
        gw_reject(slot, msg_id, 0, 0, reject_reason::kAlreadyLoggedOn, kLogon);
        rec.outcome = kGwRejected;
        rec.reason = reject_reason::kAlreadyLoggedOn;
      } else {
        std::uint8_t status = logon_status::kOk;
        if (l->session_id == 0) status = logon_status::kInvalid;
        else if (active_sessions.count(l->session_id)) status = logon_status::kDuplicate;
        if (status == logon_status::kOk) {
          c.logged_on = true;
          c.session_id = l->session_id;
          c.expected_seq = 1;
          active_sessions.insert(l->session_id);
          rec.outcome = kLogonOk;
        } else {
          c.close_after_flush = true;
          pfds_dirty = true;
          rec.outcome = kLogonRefused;
          rec.reason = status;
        }
        rec.session_id = l->session_id;
        LogonResponse r;
        r.session_id = l->session_id;
        r.status = status;
        write_msg(slot, msg_id, r);
      }
      gw_in.push(rec);
      return;
    }

    if (std::holds_alternative<Logout>(msg)) {
      rec.msg_type = kLogout;
      if (!c.logged_on) {
        c.close_after_flush = true;
        pfds_dirty = true;
        rec.outcome = kGwRejected;
      } else {
        InMsg in;
        in.kind = InMsg::kLogout;
        fill_route(in, slot, msg_id, t);
        push_inbound(in);
        c.logout_pending = true;
        pfds_dirty = true;
        rec.outcome = kLogoutForwarded;
      }
      gw_in.push(rec);
      return;
    }

    // NewOrder / Cancel / Modify
    InMsg in;
    std::uint8_t type = 0;
    std::uint8_t bad_enum = 0;
    if (const NewOrder* o = std::get_if<NewOrder>(&msg)) {
      type = kNewOrder;
      in.kind = InMsg::kNewOrder;
      in.client_seq = o->client_seq;
      in.client_order_id = o->client_order_id;
      in.price = o->price;
      in.qty = o->qty;
      in.side = o->side;
      in.ord_type = o->ord_type;
      in.tif = o->tif;
      const bool side_ok = o->side == side::kBuy || o->side == side::kSell;
      const bool type_ok = o->ord_type == ord_type::kLimit || o->ord_type == ord_type::kMarket;
      const bool tif_ok = o->ord_type == ord_type::kMarket || (o->tif >= tif::kGTC && o->tif <= tif::kFOK);
      bad_enum = !(side_ok && type_ok && tif_ok);
    } else if (const Cancel* x = std::get_if<Cancel>(&msg)) {
      type = kCancel;
      in.kind = InMsg::kCancel;
      in.client_seq = x->client_seq;
      in.client_order_id = x->client_order_id;
    } else if (const Modify* m = std::get_if<Modify>(&msg)) {
      type = kModify;
      in.kind = InMsg::kModify;
      in.client_seq = m->client_seq;
      in.client_order_id = m->client_order_id;
      in.price = m->new_price;
      in.qty = m->new_qty;
    }
    rec.msg_type = type;
    rec.client_seq = in.client_seq;

    std::uint8_t reason = 0;
    if (!c.logged_on) {
      reason = reject_reason::kNotLoggedOn;
    } else if (in.client_seq != c.expected_seq) {
      reason = reject_reason::kBadSequence;  // expected_seq does not advance
    } else {
      ++c.expected_seq;
      if (bad_enum) reason = reject_reason::kInvalidEnum;
    }
    if (reason) {
      gw_reject(slot, msg_id, in.client_seq, in.client_order_id, reason, type);
      rec.outcome = kGwRejected;
      rec.reason = reason;
    } else {
      fill_route(in, slot, msg_id, t);
      push_inbound(in);
    }
    gw_in.push(rec);
  }

  void fill_route(InMsg& in, std::size_t slot, std::uint64_t msg_id, std::int64_t t) {
    const Conn& c = conns[slot];
    in.slot = static_cast<std::uint16_t>(slot);
    in.conn_id = c.conn_id;
    in.session_id = c.session_id;
    in.msg_id = msg_id;
    in.t_gw_in = t;
  }

  void push_inbound(const InMsg& in) {
    // Reads only happen with kInboundReserve free slots, so this only spins
    // for control messages pushed outside a read (disconnects).
    while (!inbound.push(in)) cpu_relax();
  }

  void gw_reject(std::size_t slot, std::uint64_t msg_id, std::uint64_t client_seq,
                 std::uint64_t client_order_id, std::uint8_t reason, std::uint8_t ref_type) {
    Reject r;
    r.client_seq = client_seq;
    r.client_order_id = client_order_id;
    r.reason = reason;
    r.ref_msg_type = ref_type;
    write_msg(slot, msg_id, r, utc_ns());
  }

  // Encode, assign exchange_seq, append to the connection's write buffer.
  // exchange_seq is assigned here, at write time, because both threads
  // produce messages for a session; numbering in write order is the only way
  // to keep the sequence gap-free and equal to wire order.
  template <class M>
  void write_msg(std::size_t slot, std::uint64_t msg_id, M m, std::uint64_t ts = 0) {
    Conn& c = conns[slot];
    m.exchange_seq = ++c.exchange_seq;
    m.exchange_ts = ts ? ts : (m.exchange_ts ? m.exchange_ts : utc_ns());
    std::uint8_t tmp[kMaxMessageSize];
    const std::size_t n = encode(ExchangeMsg{m}, tmp);
    c.wbuf.insert(c.wbuf.end(), tmp, tmp + n);
    gw_out.push({msg_id, c.conn_id, m.exchange_seq, m.exchange_ts, steady_ns(), tmp[2]});
    if (c.wbuf.size() - c.woff > cfg.write_buffer_limit) {
      io_events.push({steady_ns(), c.conn_id, c.wbuf.size() - c.woff, 'O'});
      peer_closed(slot);
    }
  }

  void drain_outbound() {
    OutMsg o;
    for (int budget = 4096; budget > 0 && outbound.pop(o); --budget) {
      switch (o.kind) {
        case OutMsg::kMdTrade: md_add(MdTrade{o.exchange_ts, o.match_id, o.price, o.qty, o.side}); continue;
        case OutMsg::kMdBook: md_add(MdBookUpdate{o.exchange_ts, o.price, o.level_qty, o.side}); continue;
        case OutMsg::kMdEnd: md_send(); continue;
        default: break;
      }
      if (o.slot >= conns.size() || !conns[o.slot].open || conns[o.slot].conn_id != o.conn_id) {
        ++dropped_to_dead_conn;  // connection closed after the engine produced this
        continue;
      }
      const std::size_t slot = o.slot;
      switch (o.kind) {
        case OutMsg::kAck: {
          Ack a;
          a.exchange_ts = o.exchange_ts;
          a.client_seq = o.client_seq;
          a.client_order_id = o.client_order_id;
          a.exchange_order_id = o.exchange_order_id;
          a.price = o.price;
          a.leaves_qty = o.leaves_qty;
          a.ack_type = o.ack_type;
          a.side = o.side;
          write_msg(slot, o.msg_id, a);
          break;
        }
        case OutMsg::kReject: {
          Reject r;
          r.exchange_ts = o.exchange_ts;
          r.client_seq = o.client_seq;
          r.client_order_id = o.client_order_id;
          r.reason = o.reason;
          r.ref_msg_type = o.ref_msg_type;
          write_msg(slot, o.msg_id, r);
          break;
        }
        case OutMsg::kFill: {
          Fill f;
          f.exchange_ts = o.exchange_ts;
          f.client_order_id = o.client_order_id;
          f.exchange_order_id = o.exchange_order_id;
          f.match_id = o.match_id;
          f.price = o.price;
          f.qty = o.qty;
          f.leaves_qty = o.leaves_qty;
          f.side = o.side;
          f.liquidity = o.liquidity;
          write_msg(slot, o.msg_id, f);
          break;
        }
        case OutMsg::kCancelAck: {
          CancelAck x;
          x.exchange_ts = o.exchange_ts;
          x.client_seq = o.client_seq;
          x.client_order_id = o.client_order_id;
          x.exchange_order_id = o.exchange_order_id;
          x.canceled_qty = o.qty;
          x.reason = o.reason;
          write_msg(slot, o.msg_id, x);
          break;
        }
        case OutMsg::kCloseConn:
          conns[slot].close_after_flush = true;
          pfds_dirty = true;
          break;
        default: break;
      }
    }
  }

  void md_add(const MdMsg& m) {
    if (!md_open) {
      md.begin(feed_seq);
      md_open = true;
    }
    if (!md.add(m)) {  // one event's data exceeds a packet: split it
      md_send();
      md.begin(feed_seq);
      md_open = true;
      md.add(m);
    }
  }

  void md_send() {
    if (!md_open) return;
    for (const sockaddr_in& s : subscribers)
      sendto(md_fd, md.data(), md.size(), 0, reinterpret_cast<const sockaddr*>(&s), sizeof(s));
    feed_seq += md.count();
    md_open = false;
    ++md_packets;
    last_md_send = steady_ns();
  }

  void heartbeat() {
    if (subscribers.empty() || md_open) return;
    const std::int64_t now = steady_ns();
    if (now - last_md_send < 1'000'000'000) return;
    MdPacketBuilder hb;
    hb.begin(feed_seq);
    for (const sockaddr_in& s : subscribers)
      sendto(md_fd, hb.data(), hb.size(), 0, reinterpret_cast<const sockaddr*>(&s), sizeof(s));
    last_md_send = now;
    ++md_heartbeats;
  }

  void flush(std::size_t slot) {
    Conn& c = conns[slot];
    while (c.woff < c.wbuf.size()) {
      const ssize_t n = ::send(c.fd, c.wbuf.data() + c.woff, c.wbuf.size() - c.woff, kSendFlags);
      if (n > 0) {
        c.woff += static_cast<std::size_t>(n);
        continue;
      }
      if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)) return;
      peer_closed(slot);
      return;
    }
    c.wbuf.clear();
    c.woff = 0;
  }

  // The connection is gone (peer closed, error, framing error, or overflow).
  // If the session was logged on and hasn't already asked to log out, the
  // engine must cancel its orders: send SessionClosed through the same ring,
  // so it is ordered after everything the session already sent.
  void peer_closed(std::size_t slot) {
    Conn& c = conns[slot];
    if (!c.open) return;
    if (c.logged_on && !c.logout_pending) {
      InMsg in;
      in.kind = InMsg::kSessionClosed;
      fill_route(in, slot, next_msg_id++, steady_ns());
      push_inbound(in);
    }
    close_conn(slot);
  }

  void close_conn(std::size_t slot) {
    Conn& c = conns[slot];
    if (!c.open) return;
    ::close(c.fd);
    if (c.logged_on) active_sessions.erase(c.session_id);
    io_events.push({steady_ns(), c.conn_id, slot, 'C'});
    c.open = false;
    c.fd = -1;
    c.wbuf = {};
    pfds_dirty = true;
    c.reader = FrameReader{};
  }

  // ================================================================ engine thread

  void engine_loop(const std::atomic<bool>& stop) {
    tune_thread(cfg.engine_cpu);
    out.reserve(16 * 1024);
    grows_seen = core.table_grows();
    if (cfg.hidden.batch_enabled) {
      batch_loop(stop);
      return;
    }
    InMsg m;
    while (!stop.load(std::memory_order_relaxed)) {
      if (!inbound.pop(m)) {
        cpu_relax();
        continue;
      }
      const std::uint32_t depth = static_cast<std::uint32_t>(inbound.size_consumer());
      const std::int64_t t0 = steady_ns();
      process(m, depth, t0, t0, -1);
    }
  }

  // Behavior (a): messages wait in the Batcher until their window's boundary.
  // The phase is set by when this thread starts, so it differs from run to run.
  void batch_loop(const std::atomic<bool>& stop) {
    const std::int64_t n = static_cast<std::int64_t>(cfg.hidden.batch_interval_us) * 1000;
    batch_origin = steady_ns();
    Batcher<InMsg> b(batch_origin, n);
    std::int64_t next_id = 0;
    auto run_batch = [&] {
      const std::int64_t window = b.window(), boundary = b.boundary();
      auto& work = b.take();
      const std::int64_t t_start = steady_ns();
      const std::uint64_t utc_start = utc_ns();
      const std::int64_t id = next_id++;
      for (std::size_t i = 0; i < work.size(); ++i) {
        const auto depth = static_cast<std::uint32_t>(work.size() - i - 1 + inbound.size_consumer());
        process(work[i].msg, depth, steady_ns(), work[i].t_dequeue, id);
      }
      const std::int64_t t_end = steady_ns();
      const bool overrun = t_end > boundary + n;
      batch_overruns += overrun;
      batches.push({id, window, boundary, t_start, utc_start, t_end, static_cast<std::uint32_t>(work.size()),
                    overrun});
    };
    InMsg m;
    while (!stop.load(std::memory_order_relaxed)) {
      if (inbound.pop(m)) {
        const std::int64_t t = steady_ns();
        if (b.due(t)) run_batch();  // the boundary passed: m belongs to a later window
        b.add(m, t);
        continue;
      }
      if (b.due(steady_ns())) run_batch();
      else cpu_relax();
    }
  }

  // Applies one message to the core and records it. Unchanged matching logic.
  void process(const InMsg& m, std::uint32_t depth, std::int64_t t0, std::int64_t t_dequeue,
               std::int64_t batch_id) {
    const std::uint64_t ts = utc_ns();  // exchange_ts: immediately before the engine call
    out.clear();
    core.handle(m, ts, out);
    // t1 is taken when matching is done and before the results are published:
    // once pushed, the I/O thread may write them before this thread reads the
    // clock again. The push (and any stall, logged separately) therefore
    // counts toward the outbound stage, which keeps the logged times causal.
    const std::int64_t t1 = steady_ns();
    for (const OutMsg& o : out) push_outbound(o);
    engine.push({m.msg_id, m.conn_id, ts, m.t_gw_in, t0, t1, depth, static_cast<std::uint32_t>(out.size()), m.kind,
                 t_dequeue, batch_id});
    if (core.table_grows() != grows_seen) {
      grows_seen = core.table_grows();
      eng_events.push({t1, m.conn_id, grows_seen, 'G'});
    }
  }

  // Engine thread scratch state.
  std::vector<OutMsg> out;
  std::size_t grows_seen = 0;

  // Every wait for room in the outbound ring is recorded, so later
  // milestones can rule it out (or in) as a source of delay.
  void push_outbound(const OutMsg& o) {
    if (outbound.push(o)) return;
    const std::int64_t t0 = steady_ns();
    while (!outbound.push(o)) cpu_relax();
    stalls.push({o.msg_id, t0, steady_ns()});
  }
};

// ================================================================ Exchange

Exchange::Exchange(const RuntimeConfig& cfg) : impl_(std::make_unique<Impl>(cfg)) {}
Exchange::~Exchange() {
  if (impl_->listen_fd >= 0) ::close(impl_->listen_fd);
  if (impl_->md_fd >= 0) ::close(impl_->md_fd);
}

void Exchange::bind() {
  Impl& s = *impl_;
  auto make_addr = [&](std::uint16_t port) {
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    if (inet_pton(AF_INET, s.cfg.bind_addr.c_str(), &a.sin_addr) != 1)
      throw std::runtime_error("bad bind address " + s.cfg.bind_addr);
    return a;
  };
  auto bound_port = [](int fd) {
    sockaddr_in a{};
    socklen_t len = sizeof(a);
    getsockname(fd, reinterpret_cast<sockaddr*>(&a), &len);
    return ntohs(a.sin_port);
  };
  const int one = 1;

  s.listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
  setsockopt(s.listen_fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
  sockaddr_in a = make_addr(s.cfg.order_port);
  if (::bind(s.listen_fd, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0 || ::listen(s.listen_fd, 64) != 0)
    throw std::runtime_error(std::string("order port bind/listen failed: ") + std::strerror(errno));
  set_nonblocking(s.listen_fd);
  s.order_port = bound_port(s.listen_fd);

  s.md_fd = ::socket(AF_INET, SOCK_DGRAM, 0);
  sockaddr_in m = make_addr(s.cfg.md_port);
  if (::bind(s.md_fd, reinterpret_cast<sockaddr*>(&m), sizeof(m)) != 0)
    throw std::runtime_error(std::string("md port bind failed: ") + std::strerror(errno));
  const int sndbuf = 4 << 20;
  setsockopt(s.md_fd, SOL_SOCKET, SO_SNDBUF, &sndbuf, sizeof(sndbuf));
  set_nonblocking(s.md_fd);
  s.md_port = bound_port(s.md_fd);
}

std::uint16_t Exchange::order_port() const { return impl_->order_port; }
std::uint16_t Exchange::md_port() const { return impl_->md_port; }

void Exchange::run(const std::atomic<bool>& stop) {
  std::thread engine([&] { impl_->engine_loop(stop); });
  std::thread io([&] { impl_->io_loop(stop); });
  io.join();
  engine.join();
}

std::string Exchange::summary() const {
  const Impl& s = *impl_;
  char buf[1024];
  std::snprintf(buf, sizeof(buf),
                "engine_msgs=%zu gw_in=%zu gw_out=%zu outbound_stalls=%zu table_grows=%zu "
                "md_packets=%llu md_heartbeats=%llu dropped_to_closed_conn=%llu truth_dropped=%zu "
                "io_mode=%s io_iterations=%llu io_loop_ns=%lld batch_enabled=%d batch_interval_us=%llu "
                "batches=%zu batch_overruns=%llu",
                s.engine.rows.size() + s.engine.dropped, s.gw_in.rows.size() + s.gw_in.dropped,
                s.gw_out.rows.size() + s.gw_out.dropped, s.stalls.rows.size() + s.stalls.dropped,
                s.core.table_grows(), static_cast<unsigned long long>(s.md_packets),
                static_cast<unsigned long long>(s.md_heartbeats),
                static_cast<unsigned long long>(s.dropped_to_dead_conn),
                s.gw_in.dropped + s.gw_out.dropped + s.engine.dropped + s.stalls.dropped + s.batches.dropped,
                s.cfg.io_mode.c_str(),
                static_cast<unsigned long long>(s.io_iterations), static_cast<long long>(s.io_t_end - s.io_t_start),
                s.cfg.hidden.batch_enabled ? 1 : 0, static_cast<unsigned long long>(s.cfg.hidden.batch_interval_us),
                s.batches.rows.size() + s.batches.dropped, static_cast<unsigned long long>(s.batch_overruns));
  return buf;
}

void Exchange::write_truth() const {
  const Impl& s = *impl_;
  if (s.cfg.truth_dir.empty()) return;
  namespace fs = std::filesystem;
  fs::create_directories(s.cfg.truth_dir);
  auto open = [&](const char* name) {
    const std::string p = (fs::path(s.cfg.truth_dir) / name).string();
    FILE* f = std::fopen(p.c_str(), "w");
    if (!f) throw std::runtime_error("cannot write " + p);
    return f;
  };
  using ull = unsigned long long;
  using ll = long long;

  FILE* f = open("gateway_in.csv");
  std::fprintf(f, "msg_id,conn_id,session_id,msg_type,client_seq,t_gw_in_ns,outcome,reason\n");
  for (const auto& r : s.gw_in.rows)
    std::fprintf(f, "%llu,%llu,%u,%c,%llu,%lld,%u,%u\n", (ull)r.msg_id, (ull)r.conn_id, r.session_id,
                 r.msg_type ? r.msg_type : '?', (ull)r.client_seq, (ll)r.t_gw_in, r.outcome, r.reason);
  std::fclose(f);

  f = open("engine.csv");
  std::fprintf(f,
               "msg_id,conn_id,kind,t_gw_in_ns,t_engine_start_ns,t_engine_end_ns,exchange_ts_ns,"
               "inbound_depth,n_out,t_dequeue_ns,batch_id\n");
  for (const auto& r : s.engine.rows)
    std::fprintf(f, "%llu,%llu,%u,%lld,%lld,%lld,%llu,%u,%u,%lld,%lld\n", (ull)r.msg_id, (ull)r.conn_id, r.kind,
                 (ll)r.t_gw_in, (ll)r.t_engine_start, (ll)r.t_engine_end, (ull)r.exchange_ts,
                 r.inbound_depth, r.n_out, (ll)r.t_dequeue, (ll)r.batch_id);
  std::fclose(f);

  // Written for every run (empty unless batching) so readers need no special case.
  f = open("batches.csv");
  std::fprintf(f, "batch_id,window,boundary_ns,t_start_ns,utc_start_ns,t_end_ns,n_msgs,overrun,origin_ns,"
                  "interval_ns\n");
  const long long n_ns = static_cast<long long>(s.cfg.hidden.batch_interval_us) * 1000;
  for (const auto& r : s.batches.rows)
    std::fprintf(f, "%lld,%lld,%lld,%lld,%llu,%lld,%u,%d,%lld,%lld\n", (ll)r.batch_id, (ll)r.window,
                 (ll)r.boundary, (ll)r.t_start, (ull)r.utc_start, (ll)r.t_end, r.n_msgs, r.overrun ? 1 : 0,
                 (ll)s.batch_origin, n_ns);
  std::fclose(f);

  f = open("gateway_out.csv");
  std::fprintf(f, "msg_id,conn_id,exchange_seq,msg_type,exchange_ts_ns,t_gw_out_ns\n");
  for (const auto& r : s.gw_out.rows)
    std::fprintf(f, "%llu,%llu,%llu,%c,%llu,%lld\n", (ull)r.msg_id, (ull)r.conn_id, (ull)r.exchange_seq,
                 r.msg_type, (ull)r.exchange_ts, (ll)r.t_gw_out);
  std::fclose(f);

  f = open("outbound_stalls.csv");
  std::fprintf(f, "msg_id,t_start_ns,t_end_ns,duration_ns\n");
  for (const auto& r : s.stalls.rows)
    std::fprintf(f, "%llu,%lld,%lld,%lld\n", (ull)r.msg_id, (ll)r.t_start, (ll)r.t_end, (ll)(r.t_end - r.t_start));
  std::fclose(f);

  f = open("events.csv");
  std::fprintf(f, "t_ns,thread,kind,conn_id,value\n");
  for (const auto& r : s.io_events.rows)
    std::fprintf(f, "%lld,io,%c,%llu,%llu\n", (ll)r.t, r.kind, (ull)r.conn_id, (ull)r.value);
  for (const auto& r : s.eng_events.rows)
    std::fprintf(f, "%lld,engine,%c,%llu,%llu\n", (ll)r.t, r.kind, (ull)r.conn_id, (ull)r.value);
  std::fclose(f);

  f = open("summary.txt");
  std::fprintf(f, "%s\n", summary().c_str());
  std::fclose(f);
}

}  // namespace obx
