// Integration test client for obexchange (run by tests/integration.sh).
//
//   obitest --order-port P --md-port Q [--events N] [--seed S]
//
// 1. Scripted scenarios over real sockets: logon rules, sequence and field
//    rejects, a cross between two sessions, cancels, FOK/IOC, modify, cancel
//    on disconnect, logout.
// 2. Lockstep replay: three sessions send a generated order flow one message
//    at a time, waiting for every response. Because processing order is then
//    known, the same flow is applied to a local ob::OrderBook and every Ack,
//    Reject, CancelAck and Fill must match it exactly.
// Throughout: exchange_seq is gap-free per session, exchange_ts never goes
// backwards within a session, every match_id has exactly two fills and one
// market data trade with the same price/qty, the feed has no sequence gaps,
// and at the end the book rebuilt from market data equals the local book.

#include <arpa/inet.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "exchange/clock.hpp"
#include "exchange/protocol.hpp"
#include "orderbook/order_book.hpp"
#include "orderbook/order_flow.hpp"

using namespace obx;

namespace {

int g_fail = 0;
#define EXPECT(cond, ...)                                                   \
  do {                                                                      \
    if (!(cond)) {                                                          \
      ++g_fail;                                                             \
      std::fprintf(stderr, "  FAIL %s:%d: %s  ", __FILE__, __LINE__, #cond); \
      std::fprintf(stderr, __VA_ARGS__);                                    \
      std::fprintf(stderr, "\n");                                           \
      if (g_fail > 20) std::exit(1);                                        \
    }                                                                       \
  } while (0)

std::uint16_t g_order_port = 0, g_md_port = 0;

struct FillRec {
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  int fills = 0;
  bool md_seen = false;
};
std::map<std::uint64_t, FillRec> g_matches;  // every Fill any session received

// ------------------------------------------------------------------ TCP session

class Session {
 public:
  explicit Session(const char* name) : name_(name) {
    fd_ = ::socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a{};
    a.sin_family = AF_INET;
    a.sin_port = htons(g_order_port);
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    if (::connect(fd_, reinterpret_cast<sockaddr*>(&a), sizeof(a)) != 0) {
      std::perror("connect");
      std::exit(1);
    }
    const int one = 1;
    setsockopt(fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
  }
  ~Session() { close(); }
  void close() {
    if (fd_ >= 0) ::close(fd_);
    fd_ = -1;
  }

  void send(const ClientMsg& m) {
    std::uint8_t buf[kMaxMessageSize];
    const std::size_t n = encode(m, buf);
    if (::send(fd_, buf, n, 0) != static_cast<ssize_t>(n)) {
      std::perror("send");
      std::exit(1);
    }
  }
  std::uint64_t next_seq() { return ++seq_; }
  void send_new(std::uint64_t cl, std::uint8_t sd, std::int64_t px, std::uint32_t qty,
                std::uint8_t t = tif::kGTC, std::uint8_t ot = ord_type::kLimit) {
    send(NewOrder{next_seq(), cl, px, qty, sd, ot, t});
  }
  bool logon(std::uint32_t id) {
    send(Logon{id});
    auto r = recv_as<LogonResponse>();
    return r && r->status == logon_status::kOk;
  }

  // Next message, or nullopt on timeout / connection closed.
  std::optional<ExchangeMsg> recv(int timeout_ms = 2000) {
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
    for (;;) {
      ExchangeMsg m;
      const DecodeError e = reader_.next_exchange(m);
      if (e == DecodeError::None) {
        check(m);
        return m;
      }
      if (e != DecodeError::NeedMore) {
        EXPECT(false, "%s: decode error %s", name_, to_string(e));
        return std::nullopt;
      }
      const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(
                            deadline - std::chrono::steady_clock::now())
                            .count();
      if (left <= 0) return std::nullopt;
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, static_cast<int>(left)) <= 0) return std::nullopt;
      const ssize_t n = ::recv(fd_, reader_.prepare(65536), 65536, 0);
      if (n <= 0) {
        closed_ = true;
        return std::nullopt;
      }
      reader_.commit(static_cast<std::size_t>(n));
    }
  }
  template <class T>
  std::optional<T> recv_as(int timeout_ms = 2000) {
    auto m = recv(timeout_ms);
    if (!m) {
      EXPECT(false, "%s: expected a message, got timeout/close", name_);
      return std::nullopt;
    }
    if (!std::holds_alternative<T>(*m)) {
      EXPECT(false, "%s: unexpected message type (variant index %zu)", name_, m->index());
      return std::nullopt;
    }
    return std::get<T>(*m);
  }
  // True if the exchange closed the connection (read returns 0).
  bool wait_closed(int timeout_ms = 2000) {
    while (!closed_) {
      if (!recv(timeout_ms)) break;
    }
    return closed_;
  }
  bool idle(int timeout_ms = 100) { return reader_.buffered() == 0 && !recv(timeout_ms); }

 private:
  void check(const ExchangeMsg& m) {
    const std::uint64_t seq = std::visit([](const auto& x) { return x.exchange_seq; }, m);
    const std::uint64_t ts = std::visit([](const auto& x) { return x.exchange_ts; }, m);
    EXPECT(seq == last_seq_ + 1, "%s: exchange_seq %llu after %llu", name_, (unsigned long long)seq,
           (unsigned long long)last_seq_);
    EXPECT(ts >= last_ts_, "%s: exchange_ts went backwards", name_);
    const std::uint64_t now = utc_ns();
    EXPECT(ts <= now && now - ts < 60'000'000'000ULL, "%s: exchange_ts implausible", name_);
    last_seq_ = seq;
    last_ts_ = ts;
    if (const Fill* f = std::get_if<Fill>(&m)) {
      FillRec& r = g_matches[f->match_id];
      if (r.fills > 0) EXPECT(r.price == f->price && r.qty == f->qty, "fill pair mismatch");
      r.price = f->price;
      r.qty = f->qty;
      ++r.fills;
    }
  }

  const char* name_;
  int fd_ = -1;
  bool closed_ = false;
  std::uint64_t seq_ = 0;
  std::uint64_t last_seq_ = 0;
  std::uint64_t last_ts_ = 0;
  FrameReader reader_;
};

// ------------------------------------------------------------------ market data

class MdListener {
 public:
  MdListener() {
    fd_ = ::socket(AF_INET, SOCK_DGRAM, 0);
    const int rcv = 8 << 20;
    setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &rcv, sizeof(rcv));
    sockaddr_in a{};
    a.sin_family = AF_INET;
    inet_pton(AF_INET, "127.0.0.1", &a.sin_addr);
    ::bind(fd_, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    sockaddr_in ex{};
    ex.sin_family = AF_INET;
    ex.sin_port = htons(g_md_port);
    inet_pton(AF_INET, "127.0.0.1", &ex.sin_addr);
    std::uint8_t sub[kSubscribeSize];
    encode_subscription(kSubscribe, sub);
    sendto(fd_, sub, sizeof(sub), 0, reinterpret_cast<sockaddr*>(&ex), sizeof(ex));
  }
  ~MdListener() { ::close(fd_); }

  // Read every packet currently available (waiting up to timeout_ms for the first).
  void poll_all(int timeout_ms = 0) {
    std::uint8_t buf[2048];
    std::vector<MdMsg> msgs;
    for (;;) {
      pollfd p{fd_, POLLIN, 0};
      if (poll(&p, 1, timeout_ms) <= 0) return;
      timeout_ms = 0;
      const ssize_t n = ::recv(fd_, buf, sizeof(buf), 0);
      if (n <= 0) return;
      MdPacketHeader h;
      EXPECT(parse_md_packet(buf, static_cast<std::size_t>(n), h, msgs), "malformed md packet");
      if (h.count == 0) {
        ++heartbeats;
        continue;
      }
      if (next_seq_ != 0) EXPECT(h.feed_seq == next_seq_, "feed gap: got %llu want %llu",
                                 (unsigned long long)h.feed_seq, (unsigned long long)next_seq_);
      next_seq_ = h.feed_seq + h.count;
      ++packets;
      for (const MdMsg& m : msgs) {
        if (const MdBookUpdate* b = std::get_if<MdBookUpdate>(&m)) {
          book[{b->side, b->price}] = b->level_qty;
        } else {
          const MdTrade& t = std::get<MdTrade>(m);
          trades.push_back(t);
        }
      }
    }
  }
  std::uint64_t level(std::uint8_t sd, std::int64_t px) const {
    auto it = book.find({sd, px});
    return it == book.end() ? 0 : it->second;
  }

  std::map<std::pair<std::uint8_t, std::int64_t>, std::uint64_t> book;
  std::vector<MdTrade> trades;
  std::size_t packets = 0, heartbeats = 0;

 private:
  int fd_ = -1;
  std::uint64_t next_seq_ = 0;
};

void settle() { std::this_thread::sleep_for(std::chrono::milliseconds(20)); }

// ------------------------------------------------------------------ scenarios

void scenarios(MdListener& md) {
  std::printf("scenarios...\n");
  Session a("A"), b("B");
  EXPECT(a.logon(11), "A logon");
  EXPECT(b.logon(12), "B logon");

  {  // duplicate and invalid session ids are refused and disconnected
    Session d("dup");
    d.send(Logon{11});
    auto r = d.recv_as<LogonResponse>();
    EXPECT(r && r->status == logon_status::kDuplicate, "duplicate logon status");
    EXPECT(d.wait_closed(), "duplicate logon closes connection");
    Session z("zero");
    z.send(Logon{0});
    r = z.recv_as<LogonResponse>();
    EXPECT(r && r->status == logon_status::kInvalid, "zero session id");
  }
  {  // orders before logon; second logon
    Session n("nolog");
    n.send(NewOrder{1, 1, 100, 1, side::kBuy, ord_type::kLimit, tif::kGTC});
    auto r = n.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kNotLoggedOn, "not logged on");
    EXPECT(n.logon(14), "late logon");
    n.send(Logon{14});
    r = n.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kAlreadyLoggedOn, "second logon");
  }
  {  // sequence and enum checks
    a.send(NewOrder{5, 900, 100, 1, side::kBuy, ord_type::kLimit, tif::kGTC});
    auto r = a.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kBadSequence && r->client_seq == 5, "bad sequence");
    a.send(NewOrder{a.next_seq(), 901, 100, 1, 3, ord_type::kLimit, tif::kGTC});  // seq 1, side 3
    r = a.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kInvalidEnum && r->client_seq == 1, "bad side");
    a.send(NewOrder{a.next_seq(), 902, 70000, 1, side::kBuy, ord_type::kLimit, tif::kGTC});
    r = a.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kInvalidPrice, "price band");
  }
  std::uint64_t a_eoid = 0;
  {  // cross between sessions
    a.send_new(1, side::kSell, 200, 10);
    auto ack = a.recv_as<Ack>();
    EXPECT(ack && ack->leaves_qty == 10 && ack->ack_type == ack_type::kNew, "A rest");
    if (ack) a_eoid = ack->exchange_order_id;
    b.send_new(1, side::kBuy, 200, 4);
    auto back = b.recv_as<Ack>();
    EXPECT(back && back->leaves_qty == 0, "B ack");
    auto bf = b.recv_as<Fill>();
    EXPECT(bf && bf->qty == 4 && bf->liquidity == liquidity::kRemoved && bf->leaves_qty == 0, "B fill");
    auto af = a.recv_as<Fill>();
    EXPECT(af && af->qty == 4 && af->liquidity == liquidity::kAdded && af->leaves_qty == 6 &&
               af->exchange_order_id == a_eoid && af->client_order_id == 1,
           "A fill");
    EXPECT(af && bf && af->match_id == bf->match_id, "match ids");
    EXPECT(af && bf && af->exchange_ts == bf->exchange_ts, "one event, one timestamp");
  }
  {  // cancel, and cancel again
    a.send(Cancel{a.next_seq(), 1});
    auto c = a.recv_as<CancelAck>();
    EXPECT(c && c->canceled_qty == 6 && c->exchange_order_id == a_eoid, "cancel ack");
    a.send(Cancel{a.next_seq(), 1});
    auto r = a.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kUnknownOrder && r->ref_msg_type == kCancel, "cancel again");
  }
  {  // FOK reject, IOC partial
    a.send_new(2, side::kSell, 210, 3);
    EXPECT(a.recv_as<Ack>().has_value(), "A rest 210");
    b.send_new(2, side::kBuy, 210, 5, tif::kFOK);
    auto r = b.recv_as<Reject>();
    EXPECT(r && r->reason == reject_reason::kFokUnfillable, "FOK");
    b.send_new(3, side::kBuy, 210, 5, tif::kIOC);
    auto ack = b.recv_as<Ack>();
    EXPECT(ack && ack->leaves_qty == 0, "IOC ack leaves 0");
    auto f = b.recv_as<Fill>();
    EXPECT(f && f->qty == 3 && f->leaves_qty == 2, "IOC fill shows open qty before cancel");
    EXPECT(a.recv_as<Fill>().has_value(), "A filled by IOC");
  }
  {  // modify down keeps the order; modify to zero cancels
    a.send_new(3, side::kBuy, 150, 8);
    EXPECT(a.recv_as<Ack>().has_value(), "A rest 150");
    a.send(Modify{a.next_seq(), 3, 150, 5});
    auto m = a.recv_as<Ack>();
    EXPECT(m && m->ack_type == ack_type::kModify && m->leaves_qty == 5, "modify down");
    a.send(Modify{a.next_seq(), 3, 150, 0});
    auto c = a.recv_as<CancelAck>();
    EXPECT(c && c->canceled_qty == 5, "modify to zero");
  }
  {  // cancel on disconnect
    Session c("C");
    EXPECT(c.logon(13), "C logon");
    c.send_new(1, side::kBuy, 190, 7);
    EXPECT(c.recv_as<Ack>().has_value(), "C rest");
    md.poll_all(200);
    EXPECT(md.level(side::kBuy, 190) == 7, "md shows C order");
    c.close();
    for (int i = 0; i < 50 && md.level(side::kBuy, 190) != 0; ++i) md.poll_all(20);
    EXPECT(md.level(side::kBuy, 190) == 0, "disconnect cancelled C's order");
  }
  {  // logout: orders cancelled, then the exchange closes the connection
    b.send_new(4, side::kSell, 230, 2);
    EXPECT(b.recv_as<Ack>().has_value(), "B rest 230");
    b.send(Logout{});
    EXPECT(b.wait_closed(), "logout closes");
    for (int i = 0; i < 50 && md.level(side::kSell, 230) != 0; ++i) md.poll_all(20);
    EXPECT(md.level(side::kSell, 230) == 0, "logout cancelled B's order");
  }
  // A's remaining orders are cancelled when it disconnects at scope end.
}

// ------------------------------------------------------------------ lockstep replay

struct Want {
  char type;  // 'A' Ack, 'J' Reject, 'C' CancelAck, 'F' Fill
  std::uint64_t cl = 0;
  std::uint8_t reason = 0, ack_type = 0, liquidity = 0, side = 0;
  std::uint32_t qty = 0, leaves = 0;
  std::int64_t price = 0;
};

std::uint8_t reason_of(ob::RejectReason r) {
  switch (r) {
    case ob::RejectReason::InvalidQty: return reject_reason::kInvalidQty;
    case ob::RejectReason::InvalidPrice: return reject_reason::kInvalidPrice;
    case ob::RejectReason::UnknownOrder: return reject_reason::kUnknownOrder;
    case ob::RejectReason::FokUnfillable: return reject_reason::kFokUnfillable;
    default: return reject_reason::kOther;
  }
}
std::uint8_t wire_side(ob::Side s) { return s == ob::Side::Buy ? side::kBuy : side::kSell; }

bool matches(const ExchangeMsg& m, const Want& w, std::string& why) {
  char buf[256];
  if (w.type == 'A') {
    const Ack* a = std::get_if<Ack>(&m);
    if (!a) return why = "expected Ack", false;
    if (a->client_order_id != w.cl || a->leaves_qty != w.leaves || a->ack_type != w.ack_type ||
        a->price != w.price || a->side != w.side) {
      std::snprintf(buf, sizeof(buf), "Ack cl=%llu leaves=%u type=%u px=%lld (want cl=%llu leaves=%u type=%u px=%lld)",
                    (unsigned long long)a->client_order_id, a->leaves_qty, a->ack_type, (long long)a->price,
                    (unsigned long long)w.cl, w.leaves, w.ack_type, (long long)w.price);
      return why = buf, false;
    }
  } else if (w.type == 'J') {
    const Reject* r = std::get_if<Reject>(&m);
    if (!r) return why = "expected Reject", false;
    if (r->client_order_id != w.cl || r->reason != w.reason) {
      std::snprintf(buf, sizeof(buf), "Reject cl=%llu reason=%u (want %llu/%u)", (unsigned long long)r->client_order_id,
                    r->reason, (unsigned long long)w.cl, w.reason);
      return why = buf, false;
    }
  } else if (w.type == 'C') {
    const CancelAck* c = std::get_if<CancelAck>(&m);
    if (!c) return why = "expected CancelAck", false;
    if (c->client_order_id != w.cl || c->canceled_qty != w.qty) return why = "CancelAck fields", false;
  } else {
    const Fill* f = std::get_if<Fill>(&m);
    if (!f) return why = "expected Fill", false;
    if (f->client_order_id != w.cl || f->qty != w.qty || f->price != w.price || f->leaves_qty != w.leaves ||
        f->liquidity != w.liquidity || f->side != w.side) {
      std::snprintf(buf, sizeof(buf), "Fill cl=%llu q=%u px=%lld leaves=%u liq=%u (want cl=%llu q=%u px=%lld leaves=%u liq=%u)",
                    (unsigned long long)f->client_order_id, f->qty, (long long)f->price, f->leaves_qty, f->liquidity,
                    (unsigned long long)w.cl, w.qty, (long long)w.price, w.leaves, w.liquidity);
      return why = buf, false;
    }
  }
  return true;
}

// Compare the book rebuilt from market data with the local replica.
void compare_md_book(MdListener& md, const ob::OrderBook& ref, std::size_t& md_levels, std::size_t& ref_levels) {
  md.poll_all(300);
  md_levels = ref_levels = 0;
  for (const auto& [k, q] : md.book) {
    if (q == 0) continue;
    ++md_levels;
    const ob::Side s = k.first == side::kBuy ? ob::Side::Buy : ob::Side::Sell;
    EXPECT(ref.volume_at(s, k.second) == q, "md level %c %lld = %llu, book has %llu", k.first == 1 ? 'B' : 'S',
           (long long)k.second, (unsigned long long)q, (unsigned long long)ref.volume_at(s, k.second));
  }
  for (ob::Side s : {ob::Side::Buy, ob::Side::Sell})
    for (const auto& [px, q] : ref.depth(s, 1'000'000)) {
      ++ref_levels;
      EXPECT(md.level(wire_side(s), px) == q, "book level %lld missing from md", (long long)px);
    }
}

std::size_t lockstep(MdListener& md, std::uint64_t seed, std::size_t n_events, ob::OrderBook& ref,
                     std::size_t& md_levels, std::size_t& ref_levels) {
  std::printf("lockstep replay: %zu events, seed %llu...\n", n_events, (unsigned long long)seed);
  constexpr int kS = 3;
  Session s0("L0"), s1("L1"), s2("L2");
  Session* ss[kS] = {&s0, &s1, &s2};
  for (int i = 0; i < kS; ++i) EXPECT(ss[i]->logon(21 + i), "lockstep logon");

  std::unordered_map<ob::OrderId, std::uint32_t> remaining;  // local live orders
  std::unordered_map<ob::OrderId, ob::Side> side_of;
  std::size_t checked = 0;
  for (int phase = 0; phase < 2; ++phase) {
    ob::FlowConfig fc;
    fc.seed = seed + phase;
    fc.num_events = phase == 0 ? n_events * 3 / 5 : n_events - n_events * 3 / 5;
    fc.min_price = 1;
    fc.realistic_cancels = phase == 0;  // phase 1 exercises unknown-order rejects
    const std::uint64_t id_offset = phase == 0 ? 0 : 1'000'000'000ULL;
    std::vector<ob::Event> events = ob::generate_flow(fc);

    for (ob::Event e : events) {
      e.id += id_offset;
      const int owner = static_cast<int>(e.id % kS);
      Session& s = *ss[owner];
      std::vector<Want> want[kS];

      // Send to the exchange.
      switch (e.type) {
        case ob::EventType::Limit:
          s.send(NewOrder{s.next_seq(), e.id, e.price, e.qty, wire_side(e.side), ord_type::kLimit,
                          static_cast<std::uint8_t>(e.tif == ob::TimeInForce::GTC   ? tif::kGTC
                                                    : e.tif == ob::TimeInForce::IOC ? tif::kIOC
                                                                                    : tif::kFOK)});
          break;
        case ob::EventType::Market:
          s.send(NewOrder{s.next_seq(), e.id, 0, e.qty, wire_side(e.side), ord_type::kMarket, tif::kGTC});
          break;
        case ob::EventType::Cancel: s.send(Cancel{s.next_seq(), e.id}); break;
        case ob::EventType::Modify: s.send(Modify{s.next_seq(), e.id, e.price, e.qty}); break;
      }

      // Apply locally and derive the expected messages.
      const auto rem_it = remaining.find(e.id);
      const std::uint32_t rem_before = rem_it == remaining.end() ? 0 : rem_it->second;
      // A Modify event doesn't carry the order's side; the exchange reports
      // the side the order was entered with.
      if (e.type == ob::EventType::Limit || e.type == ob::EventType::Market) side_of[e.id] = e.side;
      const ob::Side order_side = side_of.count(e.id) ? side_of[e.id] : e.side;
      ref.clear_trades();
      const ob::ExecResult r = ob::apply(ref, e);
      if (!r.ok()) {
        want[owner].push_back({'J', e.id, reason_of(r.reject)});
      } else if (e.type == ob::EventType::Cancel ||
                 (e.type == ob::EventType::Modify && e.qty == 0)) {
        want[owner].push_back({'C', e.id, 0, 0, 0, 0, rem_before});
        remaining.erase(e.id);
      } else {
        Want ack{'A', e.id};
        ack.ack_type = e.type == ob::EventType::Modify ? ack_type::kModify : ack_type::kNew;
        ack.leaves = r.resting;
        ack.price = e.type == ob::EventType::Market ? 0 : e.price;
        ack.side = wire_side(order_side);
        want[owner].push_back(ack);
        std::uint32_t open = e.qty;
        for (const ob::Trade& t : ref.trades()) {
          open -= t.qty;
          Want tf{'F', e.id};
          tf.qty = t.qty;
          tf.price = t.price;
          tf.leaves = open;
          tf.liquidity = liquidity::kRemoved;
          tf.side = wire_side(t.taker_side);
          want[owner].push_back(tf);
          const int mo = static_cast<int>(t.maker % kS);
          std::uint32_t& mr = remaining[t.maker];
          mr -= t.qty;
          Want mf{'F', t.maker};
          mf.qty = t.qty;
          mf.price = t.price;
          mf.leaves = mr;
          mf.liquidity = liquidity::kAdded;
          mf.side = t.taker_side == ob::Side::Buy ? side::kSell : side::kBuy;
          want[mo].push_back(mf);
          if (mr == 0) remaining.erase(t.maker);
        }
        if (r.resting > 0) remaining[e.id] = r.resting;
        else remaining.erase(e.id);
      }
      for (int i = 0; i < kS; ++i) {
        for (const Want& w : want[i]) {
          auto m = ss[i]->recv();
          if (!m) {
            EXPECT(false, "event id=%llu: session L%d timed out waiting for %c", (unsigned long long)e.id, i, w.type);
            return checked;
          }
          std::string why;
          if (!matches(*m, w, why)) {
            EXPECT(false, "event id=%llu type=%s session L%d: %s", (unsigned long long)e.id,
                   ob::to_string(e.type), i, why.c_str());
            return checked;
          }
          ++checked;
        }
      }
      md.poll_all(0);
    }
  }
  for (int i = 0; i < kS; ++i) EXPECT(ss[i]->idle(200), "session L%d has unexpected extra messages", i);
  // While the sessions are still connected, market data must equal the book.
  compare_md_book(md, ref, md_levels, ref_levels);
  return checked;  // sessions disconnect here, which cancels all their orders
}

}  // namespace

int main(int argc, char** argv) {
  std::size_t n_events = 5000;
  std::uint64_t seed = 7;
  for (int i = 1; i + 1 < argc; i += 2) {
    const std::string a = argv[i];
    if (a == "--order-port") g_order_port = static_cast<std::uint16_t>(std::atoi(argv[i + 1]));
    else if (a == "--md-port") g_md_port = static_cast<std::uint16_t>(std::atoi(argv[i + 1]));
    else if (a == "--events") n_events = std::strtoull(argv[i + 1], nullptr, 10);
    else if (a == "--seed") seed = std::strtoull(argv[i + 1], nullptr, 10);
  }
  if (!g_order_port || !g_md_port) {
    std::fprintf(stderr, "usage: obitest --order-port P --md-port Q [--events N] [--seed S]\n");
    return 2;
  }

  MdListener md;
  settle();
  scenarios(md);
  settle();
  md.poll_all(100);
  std::size_t open_levels = 0;
  for (const auto& [k, q] : md.book) open_levels += q != 0;
  EXPECT(open_levels == 0, "book not empty after scenarios (%zu levels)", open_levels);

  ob::OrderBook ref(ob::OrderBookConfig{1, 65535, 1 << 16});
  const auto t0 = std::chrono::steady_clock::now();
  std::size_t md_levels = 0, ref_levels = 0;
  const std::size_t checked = lockstep(md, seed, n_events, ref, md_levels, ref_levels);
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  // Cancel on disconnect at scale: once the lockstep sessions are gone, the
  // market data book must be empty.
  std::size_t left = 0;
  for (int i = 0; i < 50; ++i) {
    md.poll_all(20);
    left = 0;
    for (const auto& [k, q] : md.book) left += q != 0;
    if (left == 0) break;
  }
  EXPECT(left == 0, "%zu levels still on the book after all sessions disconnected", left);

  for (const MdTrade& t : md.trades) {
    auto it = g_matches.find(t.match_id);
    EXPECT(it != g_matches.end(), "md trade %llu has no fills", (unsigned long long)t.match_id);
    if (it != g_matches.end()) {
      EXPECT(it->second.price == t.price && it->second.qty == t.qty, "md trade/fill mismatch");
      it->second.md_seen = true;
    }
  }
  std::size_t bad_pairs = 0, unseen = 0;
  for (const auto& [id, r] : g_matches) {
    bad_pairs += r.fills != 2;
    unseen += !r.md_seen;
  }
  EXPECT(bad_pairs == 0, "%zu match ids without exactly two fills", bad_pairs);
  EXPECT(unseen == 0, "%zu matches missing from market data", unseen);

  std::printf("lockstep: %zu messages checked in %.2f s (%.1f us per event round trip)\n", checked, secs,
              secs * 1e6 / static_cast<double>(n_events));
  std::printf("market data: %zu packets, %zu trades, %zu matches, final book %zu levels (md) vs %zu (local)\n",
              md.packets, md.trades.size(), g_matches.size(), md_levels, ref_levels);
  std::printf("%s (%d failures)\n", g_fail == 0 ? "INTEGRATION PASSED" : "INTEGRATION FAILED", g_fail);
  return g_fail == 0 ? 0 : 1;
}
