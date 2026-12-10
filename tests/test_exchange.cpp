// Unit tests for the exchange layer: wire codec, framing, FlatMap, SpscRing,
// ExchangeCore and config parsing.
//
//   make test        -> ASan + UBSan (with the order book tests)
//   make tsan        -> ThreadSanitizer, ring tests

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <map>
#include <random>
#include <thread>
#include <unordered_map>
#include <vector>

#include "exchange/batcher.hpp"
#include "exchange/config.hpp"
#include "exchange/core.hpp"
#include "exchange/flat_map.hpp"
#include "exchange/protocol.hpp"
#include "exchange/spsc_ring.hpp"
#include "harness.hpp"

using namespace obx;
using Bytes = std::vector<std::uint8_t>;

namespace {

Bytes enc(const ClientMsg& m) {
  Bytes b(kMaxMessageSize);
  b.resize(encode(m, b.data()));
  return b;
}
Bytes enc(const ExchangeMsg& m) {
  Bytes b(kMaxMessageSize);
  b.resize(encode(m, b.data()));
  return b;
}

}  // namespace

// ================================================================ golden bytes
// Written by hand from the PROTOCOL.md tables, so the codec is checked against
// the spec rather than against itself.

TEST(golden_new_order) {
  NewOrder o;
  o.client_seq = 1;
  o.client_order_id = 0x0102030405060708ULL;
  o.price = 100;
  o.qty = 5;
  o.side = side::kBuy;
  o.ord_type = ord_type::kLimit;
  o.tif = tif::kIOC;
  const Bytes want = {
      36, 0, 'O', 1,                                   // header
      1, 0, 0, 0, 0, 0, 0, 0,                          // client_seq
      0x08, 0x07, 0x06, 0x05, 0x04, 0x03, 0x02, 0x01,  // client_order_id
      100, 0, 0, 0, 0, 0, 0, 0,                        // price
      5, 0, 0, 0,                                      // qty
      1, 1, 2, 0,                                      // side, ord_type, tif, reserved
  };
  CHECK(enc(o) == want);
  ClientMsg back;
  std::size_t used = 0;
  CHECK(decode_client(want.data(), want.size(), back, used) == DecodeError::None);
  CHECK_EQ(used, 36u);
  CHECK(std::get<NewOrder>(back) == o);
}

TEST(golden_logon_cancel_modify_logout) {
  CHECK(enc(Logon{0xAABBCCDD}) == (Bytes{12, 0, 'L', 1, 0xDD, 0xCC, 0xBB, 0xAA, 0, 0, 0, 0}));
  CHECK(enc(Logout{}) == (Bytes{4, 0, 'Q', 1}));
  CHECK(enc(Cancel{2, 3}) == (Bytes{20, 0, 'X', 1, 2, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0}));
  Modify m{4, 5, -2, 7};
  CHECK(enc(m) == (Bytes{32, 0, 'M', 1, 4, 0, 0, 0, 0, 0, 0, 0, 5, 0, 0, 0, 0, 0, 0, 0,
                         0xFE, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 7, 0, 0, 0}));
}

TEST(golden_ack) {
  const Bytes wire = {
      60, 0, 'A', 1,                                   // header
      2, 0, 0, 0, 0, 0, 0, 0,                          // exchange_seq
      0x88, 0x77, 0x66, 0x55, 0x44, 0x33, 0x22, 0x11,  // exchange_ts
      1, 0, 0, 0, 0, 0, 0, 0,                          // client_seq
      7, 0, 0, 0, 0, 0, 0, 0,                          // client_order_id
      9, 0, 0, 0, 0, 0, 0, 0,                          // exchange_order_id
      0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF,  // price = -1
      3, 0, 0, 0,                                      // leaves_qty
      1, 2, 0, 0,                                      // ack_type, side, reserved
  };
  ExchangeMsg m;
  std::size_t used = 0;
  CHECK(decode_exchange(wire.data(), wire.size(), m, used) == DecodeError::None);
  const Ack& a = std::get<Ack>(m);
  CHECK_EQ(a.exchange_seq, 2u);
  CHECK_EQ(a.exchange_ts, 0x1122334455667788ULL);
  CHECK_EQ(a.client_seq, 1u);
  CHECK_EQ(a.client_order_id, 7u);
  CHECK_EQ(a.exchange_order_id, 9u);
  CHECK_EQ(a.price, -1);
  CHECK_EQ(a.leaves_qty, 3u);
  CHECK_EQ(a.ack_type, 1);
  CHECK_EQ(a.side, 2);
  CHECK(enc(m) == wire);
}

TEST(golden_fill_reject_cancelack_logonresponse) {
  Fill f{1, 2, 3, 4, 5, 6, 7, 8, side::kSell, liquidity::kAdded};
  const Bytes fw = enc(f);
  CHECK_EQ(fw.size(), 64u);
  CHECK(fw[0] == 64 && fw[2] == 'F');
  CHECK(fw[36] == 5 && fw[44] == 6 && fw[52] == 7 && fw[56] == 8 && fw[60] == 2 && fw[61] == 1);

  Reject r{1, 2, 3, 4, reject_reason::kOther, kNewOrder};
  const Bytes rw = enc(r);
  CHECK_EQ(rw.size(), 40u);
  CHECK(rw[20] == 3 && rw[28] == 4 && rw[36] == 99 && rw[37] == 'O');

  CancelAck c{1, 2, 3, 4, 5, 6, 1};
  const Bytes cw = enc(c);
  CHECK_EQ(cw.size(), 52u);
  CHECK(cw[20] == 3 && cw[28] == 4 && cw[36] == 5 && cw[44] == 6 && cw[48] == 1);

  LogonResponse l{1, 2, 77, logon_status::kDuplicate};
  const Bytes lw = enc(l);
  CHECK_EQ(lw.size(), 28u);
  CHECK(lw[20] == 77 && lw[24] == 1);
}

TEST(golden_md_packet) {
  MdPacketBuilder b;
  b.begin(5);
  CHECK(b.add(MdTrade{1, 2, 3, 4, side::kBuy}));
  CHECK(b.add(MdBookUpdate{1, 3, 10, side::kSell}));
  const Bytes want = {
      5, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0,  // feed_seq=5, count=2
      36, 0, 'T', 1, 1, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0,
      3, 0, 0, 0, 0, 0, 0, 0, 4, 0, 0, 0, 1, 0, 0, 0,
      32, 0, 'B', 1, 1, 0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0,
      10, 0, 0, 0, 0, 0, 0, 0, 2, 0, 0, 0,
  };
  CHECK(Bytes(b.data(), b.data() + b.size()) == want);
  MdPacketHeader h;
  std::vector<MdMsg> msgs;
  CHECK(parse_md_packet(want.data(), want.size(), h, msgs));
  CHECK_EQ(h.feed_seq, 5u);
  CHECK_EQ(msgs.size(), 2u);
  CHECK(std::get<MdTrade>(msgs[0]) == (MdTrade{1, 2, 3, 4, side::kBuy}));
  CHECK(std::get<MdBookUpdate>(msgs[1]) == (MdBookUpdate{1, 3, 10, side::kSell}));
}

TEST(md_packet_respects_size_limit) {
  MdPacketBuilder b;
  b.begin(1);
  int n = 0;
  while (b.add(MdBookUpdate{1, n, 1, side::kBuy})) ++n;
  CHECK_EQ(n, static_cast<int>((kMaxMdPacketSize - kMdPacketHeaderSize) / kMdBookUpdateSize));
  CHECK(b.size() <= kMaxMdPacketSize);
  MdPacketHeader h;
  std::vector<MdMsg> msgs;
  CHECK(parse_md_packet(b.data(), b.size(), h, msgs));
  CHECK_EQ(msgs.size(), static_cast<std::size_t>(n));
  // A truncated packet is malformed.
  CHECK(!parse_md_packet(b.data(), b.size() - 1, h, msgs));
}

// ================================================================ round trip + framing

TEST(round_trip_all_messages) {
  const std::vector<ClientMsg> cm = {Logon{9}, Logout{}, NewOrder{1, 2, 3, 4, 1, 2, 3}, Cancel{5, 6},
                                     Modify{7, 8, 9, 10}};
  for (const auto& m : cm) {
    const Bytes b = enc(m);
    ClientMsg back;
    std::size_t used = 0;
    CHECK(decode_client(b.data(), b.size(), back, used) == DecodeError::None);
    CHECK(back == m);
    CHECK_EQ(used, b.size());
  }
  const std::vector<ExchangeMsg> em = {LogonResponse{1, 2, 3, 0}, Ack{1, 2, 3, 4, 5, 6, 7, 1, 2},
                                       Reject{1, 2, 3, 4, 5, 'X'}, Fill{1, 2, 3, 4, 5, 6, 7, 8, 1, 2},
                                       CancelAck{1, 2, 3, 4, 5, 6, 1}};
  for (const auto& m : em) {
    const Bytes b = enc(m);
    ExchangeMsg back;
    std::size_t used = 0;
    CHECK(decode_exchange(b.data(), b.size(), back, used) == DecodeError::None);
    CHECK(back == m);
  }
}

TEST(direction_is_enforced) {
  const Bytes ack = enc(Ack{});
  ClientMsg c;
  std::size_t used = 0;
  CHECK(decode_client(ack.data(), ack.size(), c, used) == DecodeError::UnknownType);
  const Bytes no = enc(NewOrder{});
  ExchangeMsg e;
  CHECK(decode_exchange(no.data(), no.size(), e, used) == DecodeError::UnknownType);
}

TEST(frame_reader_byte_by_byte_and_concatenated) {
  Bytes stream;
  append(stream, ClientMsg{Logon{1}});
  append(stream, ClientMsg{NewOrder{1, 10, 100, 5, 1, 1, 1}});
  append(stream, ClientMsg{Cancel{2, 10}});

  FrameReader r;
  std::vector<ClientMsg> got;
  for (std::uint8_t byte : stream) {  // one byte at a time
    r.feed(&byte, 1);
    ClientMsg m;
    while (r.next_client(m) == DecodeError::None) got.push_back(m);
  }
  CHECK_EQ(got.size(), 3u);
  CHECK(std::holds_alternative<Cancel>(got[2]));

  FrameReader r2;  // all at once
  r2.feed(stream.data(), stream.size());
  ClientMsg m;
  int n = 0;
  while (r2.next_client(m) == DecodeError::None) ++n;
  CHECK_EQ(n, 3);
  CHECK_EQ(r2.buffered(), 0u);
}

TEST(frame_reader_errors) {
  ClientMsg m;
  {
    FrameReader r;  // wrong length for the type
    Bytes b = enc(Cancel{1, 1});
    b[0] = 21;
    r.feed(b.data(), b.size());
    CHECK(r.next_client(m) == DecodeError::BadLength);
  }
  {
    FrameReader r;  // unknown type
    const Bytes b = {8, 0, 'Z', 1, 0, 0, 0, 0};
    r.feed(b.data(), b.size());
    CHECK(r.next_client(m) == DecodeError::UnknownType);
  }
  {
    FrameReader r;  // bad version
    Bytes b = enc(Logout{});
    b[3] = 2;
    r.feed(b.data(), b.size());
    CHECK(r.next_client(m) == DecodeError::BadVersion);
  }
  {
    FrameReader r;  // partial message is NeedMore, not an error
    const Bytes b = enc(NewOrder{});
    r.feed(b.data(), 10);
    CHECK(r.next_client(m) == DecodeError::NeedMore);
  }
}

TEST(frame_reader_random_bytes_never_crash) {
  // Under ASan/UBSan: arbitrary input must only ever yield clean errors.
  std::mt19937_64 rng(1234);
  int errors = 0, decoded = 0;
  for (int trial = 0; trial < 20000; ++trial) {
    FrameReader r;
    Bytes junk(rng() % 200);
    for (auto& b : junk) b = static_cast<std::uint8_t>(rng());
    if (junk.size() >= 4 && rng() % 2) {  // often make the header plausible
      junk[3] = 1;
      const std::uint8_t types[] = {'L', 'Q', 'O', 'X', 'M'};
      junk[2] = types[rng() % 5];
    }
    r.feed(junk.data(), junk.size());
    ClientMsg m;
    for (;;) {
      const DecodeError e = r.next_client(m);
      if (e == DecodeError::None) {
        ++decoded;
        continue;
      }
      if (e != DecodeError::NeedMore) ++errors;
      break;
    }
  }
  CHECK(errors > 0);
  CHECK(decoded >= 0);
}

// ================================================================ FlatMap

TEST(flat_map_matches_unordered_map) {
  struct H {
    std::size_t operator()(std::uint64_t k) const { return mix64(k); }
  };
  FlatMap<std::uint64_t, std::uint64_t, H> fm(64);
  std::unordered_map<std::uint64_t, std::uint64_t> ref;
  std::mt19937_64 rng(7);
  for (int i = 0; i < 300000; ++i) {
    const std::uint64_t k = rng() % 5000;
    switch (rng() % 3) {
      case 0: CHECK_EQ(fm.insert_or_assign(k, i), ref.insert_or_assign(k, i).second); break;
      case 1: CHECK_EQ(fm.erase(k), ref.erase(k) == 1); break;
      case 2: {
        const auto* v = fm.find(k);
        const auto it = ref.find(k);
        CHECK_EQ(v != nullptr, it != ref.end());
        if (v) CHECK_EQ(*v, it->second);
      }
    }
    CHECK_EQ(fm.size(), ref.size());
  }
  CHECK(fm.grow_count() > 0);  // started at 64 entries, so it must have grown
}

TEST(flat_map_reserved_capacity_does_not_grow) {
  struct H {
    std::size_t operator()(std::uint64_t k) const { return mix64(k); }
  };
  FlatMap<std::uint64_t, int, H> fm(10000);
  for (std::uint64_t k = 0; k < 10000; ++k) fm.insert_or_assign(k, 1);
  CHECK_EQ(fm.grow_count(), 0u);
  fm.insert_or_assign(1'000'000, 1);
  CHECK(fm.capacity() > 10000 || fm.grow_count() == 1);
}

// ================================================================ SpscRing

TEST(ring_single_thread_wraparound) {
  SpscRing<int> r(4);
  int v = 0;
  CHECK(!r.pop(v));
  for (int round = 0; round < 10; ++round) {
    for (int i = 0; i < 4; ++i) CHECK(r.push(round * 10 + i));
    CHECK(!r.push(99));  // full
    CHECK_EQ(r.size_consumer(), 4u);
    for (int i = 0; i < 4; ++i) {
      CHECK(r.pop(v));
      CHECK_EQ(v, round * 10 + i);
    }
    CHECK(!r.pop(v));
  }
}

TEST(ring_two_thread_stress) {
  constexpr std::uint64_t kN = 2'000'000;
  SpscRing<std::uint64_t> r(1024);
  std::uint64_t sum = 0, count = 0;
  bool in_order = true;
  std::thread consumer([&] {
    std::uint64_t expect = 0, v = 0;
    while (count < kN) {
      if (r.pop(v)) {
        if (v != expect) in_order = false;
        ++expect;
        sum += v;
        ++count;
      }
    }
  });
  for (std::uint64_t i = 0; i < kN; ++i)
    while (!r.push(i)) {
    }
  consumer.join();
  CHECK(in_order);
  CHECK_EQ(count, kN);
  CHECK_EQ(sum, kN * (kN - 1) / 2);
}

// ================================================================ ExchangeCore

namespace {

constexpr std::uint64_t kConnA = 101, kConnB = 202;
constexpr std::uint16_t kSlotA = 0, kSlotB = 1;

CoreConfig small_core() {
  CoreConfig c;
  c.min_price = 1;
  c.max_price = 1000;
  c.max_orders = 1024;
  c.max_conns = 8;
  return c;
}

InMsg route(InMsg m, std::uint64_t conn, std::uint16_t slot) {
  m.conn_id = conn;
  m.slot = slot;
  return m;
}
InMsg new_order(std::uint64_t conn, std::uint16_t slot, std::uint64_t cl, std::uint8_t sd, std::int64_t px,
                std::uint32_t qty, std::uint8_t t = tif::kGTC, std::uint8_t ot = ord_type::kLimit) {
  InMsg m;
  m.kind = InMsg::kNewOrder;
  m.client_seq = cl;
  m.client_order_id = cl;
  m.side = sd;
  m.price = px;
  m.qty = qty;
  m.tif = t;
  m.ord_type = ot;
  return route(m, conn, slot);
}
InMsg cancel(std::uint64_t conn, std::uint16_t slot, std::uint64_t cl) {
  InMsg m;
  m.kind = InMsg::kCancel;
  m.client_order_id = cl;
  return route(m, conn, slot);
}
InMsg modify(std::uint64_t conn, std::uint16_t slot, std::uint64_t cl, std::int64_t px, std::uint32_t qty) {
  InMsg m;
  m.kind = InMsg::kModify;
  m.client_order_id = cl;
  m.price = px;
  m.qty = qty;
  return route(m, conn, slot);
}
InMsg session_end(std::uint64_t conn, std::uint16_t slot, bool logout) {
  InMsg m;
  m.kind = logout ? InMsg::kLogout : InMsg::kSessionClosed;
  return route(m, conn, slot);
}

std::vector<OutMsg> run(ExchangeCore& c, const InMsg& m, std::uint64_t ts = 1000) {
  std::vector<OutMsg> out;
  c.handle(m, ts, out);
  return out;
}
std::vector<OutMsg> of_kind(const std::vector<OutMsg>& v, OutMsg::Kind k) {
  std::vector<OutMsg> r;
  for (const auto& o : v)
    if (o.kind == k) r.push_back(o);
  return r;
}

}  // namespace

TEST(core_resting_order_acked_with_market_data) {
  ExchangeCore c(small_core());
  const auto out = run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5), 777);
  CHECK_EQ(out.size(), 3u);  // Ack, BookUpdate, MdEnd
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  CHECK_EQ(out[0].leaves_qty, 5u);
  CHECK_EQ(out[0].ack_type, ack_type::kNew);
  CHECK_EQ(out[0].exchange_ts, 777u);
  CHECK_EQ(out[0].conn_id, kConnA);
  CHECK_EQ(out[1].kind, OutMsg::kMdBook);
  CHECK_EQ(out[1].level_qty, 5u);
  CHECK_EQ(out[1].side, side::kBuy);
  CHECK_EQ(out[2].kind, OutMsg::kMdEnd);
  CHECK_EQ(c.live_orders(), 1u);
}

TEST(core_cross_between_sessions_fills_both_sides) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kSell, 100, 3));
  run(c, new_order(kConnA, kSlotA, 2, side::kSell, 101, 4));
  const auto out = run(c, new_order(kConnB, kSlotB, 9, side::kBuy, 101, 5));
  // Ack, then per trade: taker fill + maker fill; then MD trades, book updates, end.
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  CHECK_EQ(out[0].leaves_qty, 0u);
  const auto fills = of_kind(out, OutMsg::kFill);
  CHECK_EQ(fills.size(), 4u);
  CHECK(fills[0].conn_id == kConnB && fills[0].liquidity == liquidity::kRemoved && fills[0].qty == 3 &&
        fills[0].price == 100 && fills[0].leaves_qty == 2);
  CHECK(fills[1].conn_id == kConnA && fills[1].liquidity == liquidity::kAdded && fills[1].qty == 3 &&
        fills[1].leaves_qty == 0 && fills[1].client_order_id == 1);
  CHECK(fills[2].conn_id == kConnB && fills[2].qty == 2 && fills[2].price == 101 && fills[2].leaves_qty == 0);
  CHECK(fills[3].conn_id == kConnA && fills[3].qty == 2 && fills[3].leaves_qty == 2 &&
        fills[3].client_order_id == 2);
  CHECK_EQ(fills[0].match_id, fills[1].match_id);
  CHECK_EQ(fills[2].match_id, fills[3].match_id);
  CHECK(fills[0].match_id != fills[2].match_id);
  const auto trades = of_kind(out, OutMsg::kMdTrade);
  CHECK_EQ(trades.size(), 2u);
  CHECK_EQ(trades[0].match_id, fills[0].match_id);
  CHECK_EQ(trades[0].side, side::kBuy);  // aggressor
  const auto books = of_kind(out, OutMsg::kMdBook);
  CHECK_EQ(books.size(), 2u);  // 100 removed, 101 reduced to 2
  std::map<std::int64_t, std::uint64_t> lv;
  for (const auto& b : books) lv[b.price] = b.level_qty;
  CHECK_EQ(lv[100], 0u);
  CHECK_EQ(lv[101], 2u);
  CHECK_EQ(c.live_orders(), 1u);
  // Order of outputs: trades come before book updates.
  std::size_t last_trade = 0, first_book = out.size();
  for (std::size_t i = 0; i < out.size(); ++i) {
    if (out[i].kind == OutMsg::kMdTrade) last_trade = i;
    if (out[i].kind == OutMsg::kMdBook) first_book = std::min(first_book, i);
  }
  CHECK(last_trade < first_book);
}

TEST(core_partial_fill_rests_remainder) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kSell, 100, 2));
  const auto out = run(c, new_order(kConnB, kSlotB, 2, side::kBuy, 100, 5));
  CHECK_EQ(out[0].leaves_qty, 3u);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 100), 3u);
}

TEST(core_ioc_fok_market) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kSell, 100, 2));
  auto out = run(c, new_order(kConnB, kSlotB, 2, side::kBuy, 100, 5, tif::kIOC));
  CHECK_EQ(out[0].leaves_qty, 0u);
  CHECK_EQ(of_kind(out, OutMsg::kFill).size(), 2u);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 100), 0u);  // IOC remainder not rested

  run(c, new_order(kConnA, kSlotA, 3, side::kSell, 100, 2));
  out = run(c, new_order(kConnB, kSlotB, 4, side::kBuy, 100, 5, tif::kFOK));
  CHECK_EQ(out.size(), 1u);
  CHECK_EQ(out[0].kind, OutMsg::kReject);
  CHECK_EQ(out[0].reason, reject_reason::kFokUnfillable);

  out = run(c, new_order(kConnB, kSlotB, 5, side::kBuy, 0, 10, tif::kGTC, ord_type::kMarket));
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  CHECK_EQ(out[0].price, 0);
  CHECK_EQ(out[0].leaves_qty, 0u);
  CHECK_EQ(of_kind(out, OutMsg::kFill).size(), 2u);

  out = run(c, new_order(kConnB, kSlotB, 6, side::kBuy, 0, 10, tif::kGTC, ord_type::kMarket));
  CHECK_EQ(out.size(), 1u);  // market order on empty side: Ack only, nothing traded
  CHECK_EQ(out[0].kind, OutMsg::kAck);
}

TEST(core_cancel_and_cancel_of_filled) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));
  auto out = run(c, cancel(kConnA, kSlotA, 1));
  CHECK_EQ(out[0].kind, OutMsg::kCancelAck);
  CHECK_EQ(out[0].qty, 5u);
  CHECK_EQ(c.live_orders(), 0u);
  out = run(c, cancel(kConnA, kSlotA, 1));  // already cancelled
  CHECK(out[0].kind == OutMsg::kReject && out[0].reason == reject_reason::kUnknownOrder &&
        out[0].ref_msg_type == kCancel);

  run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 100, 5));
  run(c, new_order(kConnB, kSlotB, 3, side::kSell, 100, 5));  // fills order 2
  out = run(c, cancel(kConnA, kSlotA, 2));
  CHECK_EQ(out[0].reason, reject_reason::kUnknownOrder);
  out = run(c, cancel(kConnB, kSlotB, 1));  // another session's id is unknown to B
  CHECK_EQ(out[0].reason, reject_reason::kUnknownOrder);
}

TEST(core_duplicate_client_order_id) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));
  run(c, cancel(kConnA, kSlotA, 1));
  auto out = run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));  // reuse after cancel
  CHECK_EQ(out[0].reason, reject_reason::kDuplicateClientOrderId);
  out = run(c, new_order(kConnB, kSlotB, 1, side::kBuy, 100, 5));  // other session: fine
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  // A rejected order does not consume its id.
  out = run(c, new_order(kConnA, kSlotA, 7, side::kBuy, 5000, 5));
  CHECK_EQ(out[0].reason, reject_reason::kInvalidPrice);
  out = run(c, new_order(kConnA, kSlotA, 7, side::kBuy, 100, 5));
  CHECK_EQ(out[0].kind, OutMsg::kAck);
}

TEST(core_quantity_limits) {
  ExchangeCore c(small_core());
  auto out = run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 0));
  CHECK_EQ(out[0].reason, reject_reason::kInvalidQty);
  out = run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 100, 1'000'001));
  CHECK_EQ(out[0].reason, reject_reason::kInvalidQty);
  out = run(c, new_order(kConnA, kSlotA, 3, side::kBuy, 100, 1'000'000));
  CHECK_EQ(out[0].kind, OutMsg::kAck);
}

TEST(core_modify_priority_rules) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));  // first in queue
  run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 100, 5));
  auto out = run(c, modify(kConnA, kSlotA, 1, 100, 3));  // decrease: keeps priority
  CHECK(out[0].kind == OutMsg::kAck && out[0].ack_type == ack_type::kModify && out[0].leaves_qty == 3);
  out = run(c, new_order(kConnB, kSlotB, 9, side::kSell, 100, 1));
  auto fills = of_kind(out, OutMsg::kFill);
  CHECK_EQ(fills[1].client_order_id, 1u);

  out = run(c, modify(kConnA, kSlotA, 1, 100, 10));  // increase: back of queue
  CHECK_EQ(out[0].leaves_qty, 10u);
  out = run(c, new_order(kConnB, kSlotB, 10, side::kSell, 100, 1));
  fills = of_kind(out, OutMsg::kFill);
  CHECK_EQ(fills[1].client_order_id, 2u);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 100), 14u);  // 10 + (5-1)
}

TEST(core_modify_cross_and_to_zero_and_errors) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnB, kSlotB, 1, side::kSell, 105, 2));
  run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));
  auto out = run(c, modify(kConnA, kSlotA, 1, 105, 5));  // crosses
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  CHECK_EQ(out[0].leaves_qty, 3u);
  const auto fills = of_kind(out, OutMsg::kFill);
  CHECK(fills.size() == 2 && fills[0].leaves_qty == 3 && fills[0].liquidity == liquidity::kRemoved);
  std::map<std::pair<int, std::int64_t>, std::uint64_t> lv;
  for (const auto& b : of_kind(out, OutMsg::kMdBook)) lv[{b.side, b.price}] = b.level_qty;
  CHECK_EQ(lv[std::make_pair(int(side::kBuy), std::int64_t(100))], 0u);
  CHECK_EQ(lv[std::make_pair(int(side::kBuy), std::int64_t(105))], 3u);
  CHECK_EQ(lv[std::make_pair(int(side::kSell), std::int64_t(105))], 0u);

  out = run(c, modify(kConnA, kSlotA, 1, 105, 0));  // to zero = cancel
  CHECK(out[0].kind == OutMsg::kCancelAck && out[0].qty == 3);
  out = run(c, modify(kConnA, kSlotA, 1, 105, 1));
  CHECK(out[0].reason == reject_reason::kUnknownOrder && out[0].ref_msg_type == kModify);

  run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 100, 5));
  out = run(c, modify(kConnA, kSlotA, 2, 0, 5));  // bad price: rejected, order unchanged
  CHECK_EQ(out[0].reason, reject_reason::kInvalidPrice);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 100), 5u);
}

TEST(core_session_end_cancels_only_that_session) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kBuy, 100, 5));
  run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 99, 5));
  run(c, new_order(kConnB, kSlotB, 1, side::kBuy, 100, 7));
  auto out = run(c, session_end(kConnA, kSlotA, false));
  CHECK(of_kind(out, OutMsg::kCancelAck).empty());  // session is gone: no acks
  CHECK(of_kind(out, OutMsg::kCloseConn).empty());
  CHECK_EQ(c.live_orders(), 1u);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 100), 7u);
  CHECK_EQ(c.book().volume_at(ob::Side::Buy, 99), 0u);
  CHECK_EQ(of_kind(out, OutMsg::kMdBook).size(), 2u);

  out = run(c, session_end(kConnB, kSlotB, true));  // logout: also close
  CHECK_EQ(of_kind(out, OutMsg::kCloseConn).size(), 1u);
  CHECK_EQ(c.live_orders(), 0u);

  // A new connection reusing slot A starts with no orders.
  out = run(c, new_order(303, kSlotA, 1, side::kBuy, 100, 1));
  CHECK_EQ(out[0].kind, OutMsg::kAck);
  CHECK_EQ(c.live_orders(), 1u);
}

TEST(core_self_trade_gets_both_fills) {
  ExchangeCore c(small_core());
  run(c, new_order(kConnA, kSlotA, 1, side::kSell, 100, 5));
  const auto out = run(c, new_order(kConnA, kSlotA, 2, side::kBuy, 100, 5));
  const auto fills = of_kind(out, OutMsg::kFill);
  CHECK_EQ(fills.size(), 2u);
  CHECK(fills[0].conn_id == kConnA && fills[1].conn_id == kConnA);
}

TEST(core_tables_reserved_and_growth_counted) {
  CoreConfig cfg = small_core();
  cfg.max_orders = 64;
  ExchangeCore c(cfg);
  for (std::uint64_t i = 1; i <= 64; ++i) run(c, new_order(kConnA, kSlotA, i, side::kBuy, 100, 1));
  CHECK_EQ(c.table_grows(), 0u);
  for (std::uint64_t i = 65; i <= 300; ++i) run(c, new_order(kConnA, kSlotA, i, side::kBuy, 100, 1));
  CHECK(c.table_grows() > 0);  // exceeded the reservation: still correct, but counted
  CHECK_EQ(c.live_orders(), 300u);
}

TEST(core_random_flow_matches_engine_and_md_cache) {
  // Drive the core with a random flow and check that the market data it
  // publishes always reconstructs the true book. The client order id table
  // holds every id accepted in a session, so it is sized for all 20,000.
  CoreConfig cfg = small_core();
  cfg.max_orders = 32768;
  ExchangeCore c(cfg);
  std::map<std::pair<int, std::int64_t>, std::uint64_t> md;
  std::mt19937_64 rng(99);
  std::vector<std::pair<std::uint64_t, std::uint64_t>> live;  // (conn, cl)
  for (std::uint64_t cl = 1; cl <= 20000; ++cl) {
    const std::uint64_t conn = rng() % 2 ? kConnA : kConnB;
    const std::uint16_t slot = conn == kConnA ? kSlotA : kSlotB;
    std::vector<OutMsg> out;
    const int action = static_cast<int>(rng() % 10);
    if (action < 6 || live.empty()) {
      const std::uint8_t sd = rng() % 2 ? side::kBuy : side::kSell;
      out = run(c, new_order(conn, slot, cl, sd, 490 + static_cast<std::int64_t>(rng() % 21),
                             1 + static_cast<std::uint32_t>(rng() % 9)));
      live.push_back({conn, cl});
    } else {
      const auto [cn, id] = live[rng() % live.size()];
      const std::uint16_t s = cn == kConnA ? kSlotA : kSlotB;
      out = action < 8 ? run(c, cancel(cn, s, id))
                       : run(c, modify(cn, s, id, 490 + static_cast<std::int64_t>(rng() % 21),
                                       static_cast<std::uint32_t>(rng() % 9)));
    }
    for (const auto& o : out)
      if (o.kind == OutMsg::kMdBook) md[{o.side, o.price}] = o.level_qty;
  }
  for (std::int64_t px = 480; px <= 520; ++px) {
    CHECK_EQ(md[std::make_pair(int(side::kBuy), px)], c.book().volume_at(ob::Side::Buy, px));
    CHECK_EQ(md[std::make_pair(int(side::kSell), px)], c.book().volume_at(ob::Side::Sell, px));
  }
  CHECK_EQ(c.table_grows(), 0u);
}

// ================================================================ config

TEST(config_defaults_and_full_key_set) {
  const auto r = parse_config(
      "# comment\n"
      "batch.enabled = true   # trailing comment\n"
      "batch.interval_us = 250\n"
      "delay.enabled = true\ndelay.base_ns = 1000\ndelay.slope_ns = 2000\n"
      "throttle.enabled = true\nthrottle.mode = delay\nthrottle.limit = 30\nthrottle.window_us = 5000\n"
      "tiebreak.rule = session_desc\ntiebreak.seed = 3\npublish.gateway_ts = false\n");
  CHECK(r.ok());
  CHECK(r.cfg.batch_enabled && r.cfg.batch_interval_us == 250);
  CHECK(r.cfg.delay_slope_ns == 2000 && r.cfg.throttle_mode == "delay" && r.cfg.throttle_limit == 30);
  CHECK(r.cfg.tiebreak_rule == "session_desc" && r.cfg.tiebreak_seed == 3);
  CHECK_EQ(unimplemented_features(r.cfg).size(), 3u);  // batching is implemented (milestone 4)
  CHECK(parse_config("").ok());
  CHECK(unimplemented_features(parse_config("").cfg).empty());
}

TEST(config_errors) {
  CHECK(!parse_config("batch.enable = true\n").ok());        // typo
  CHECK(!parse_config("batch.enabled = yes\n").ok());        // bad bool
  CHECK(!parse_config("batch.interval_us = 0\n").ok());      // must be > 0
  CHECK(!parse_config("throttle.mode = drop\n").ok());       // unknown mode
  CHECK(!parse_config("tiebreak.rule = random\n").ok());     // needs batching
  CHECK(!parse_config("publish.gateway_ts = true\n").ok());  // reserved
  CHECK(!parse_config("batch.enabled = true\nbatch.enabled = false\n").ok());  // duplicate
  CHECK(!parse_config("just a line\n").ok());
}

// ---- micro-batching (behavior (a)), driven with a fake clock

TEST(batcher_windows_and_boundaries) {
  Batcher<int> b(1000, 100);  // windows [1000 + 100k, 1000 + 100(k+1))
  CHECK_EQ(b.window_of(1000), 0);
  CHECK_EQ(b.window_of(1099), 0);
  CHECK_EQ(b.window_of(1100), 1);
  CHECK_EQ(b.window_of(999), -1);  // floor division before the origin
  CHECK_EQ(b.window_of(900), -1);
  CHECK_EQ(b.window_of(899), -2);
  CHECK_EQ(b.window_end(0), 1100);
  CHECK(b.empty() && !b.due(1'000'000));  // nothing pending: never due
}

TEST(batcher_membership_by_dequeue_time) {
  Batcher<int> b(0, 100);
  CHECK(b.add(1, 10));
  CHECK(b.add(2, 99));        // same window
  CHECK_EQ(b.boundary(), 100);
  CHECK(!b.due(99));
  CHECK(b.due(100));          // due exactly at the boundary
  CHECK(!b.add(3, 100));      // dequeued at the boundary: refused until the batch is taken
  CHECK_EQ(b.size(), 2u);
  auto& w = b.take();
  CHECK_EQ(w.size(), 2u);
  CHECK(w[0].msg == 1 && w[0].t_dequeue == 10 && w[1].msg == 2);  // dequeue order kept
  CHECK(b.empty());
  CHECK(b.add(3, 100));       // now it opens window 1
  CHECK_EQ(b.window(), 1);
  CHECK_EQ(b.boundary(), 200);
}

TEST(batcher_idle_windows_and_late_processing) {
  // A message dequeued long after the last batch opens its own window; empty
  // windows in between produce no batch.
  Batcher<int> b(0, 100);
  CHECK(b.add(1, 50));
  CHECK_EQ(b.take().size(), 1u);
  CHECK(b.add(2, 1234));
  CHECK_EQ(b.window(), 12);
  CHECK_EQ(b.boundary(), 1300);
  // Overrun case: the caller only looks again at 1450, past the next boundary.
  // The batch is due once; messages dequeued afterwards go to the window that
  // contains their own dequeue time.
  CHECK(b.due(1450));
  CHECK_EQ(b.take().size(), 1u);
  CHECK(b.add(3, 1451));
  CHECK_EQ(b.boundary(), 1500);
}

TEST(batcher_engine_loop_pattern_matches_window_rule) {
  // Simulate the engine loop's pattern (process a due batch before adding)
  // on random dequeue times and check every batch against the rule.
  std::mt19937_64 rng(7);
  Batcher<int> b(37, 250);
  std::int64_t t = 0;
  std::vector<std::pair<std::int64_t, std::vector<std::int64_t>>> batches;  // boundary, dequeue times
  auto flush = [&] {
    const std::int64_t boundary = b.boundary();
    std::vector<std::int64_t> ts;
    for (const auto& it : b.take()) ts.push_back(it.t_dequeue);
    batches.push_back({boundary, ts});
  };
  for (int i = 0; i < 5000; ++i) {
    t += static_cast<std::int64_t>(rng() % 400);
    if (b.due(t)) flush();
    CHECK(b.add(i, t));
  }
  if (!b.empty()) flush();
  std::size_t total = 0;
  std::int64_t prev_boundary = -1;
  for (const auto& [boundary, ts] : batches) {
    CHECK(!ts.empty());
    CHECK(boundary > prev_boundary);
    prev_boundary = boundary;
    for (std::int64_t d : ts) CHECK(d < boundary && d >= boundary - 250);  // all from the one window
    CHECK(std::is_sorted(ts.begin(), ts.end()));
    total += ts.size();
  }
  CHECK_EQ(total, 5000u);
}

int main(int argc, char** argv) { return harness::run_tests(argc, argv); }
