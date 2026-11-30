// Self-contained test runner (no external dependencies).
//
//   make test        -> builds with AddressSanitizer + UBSan and runs everything

#include <cstdio>
#include <cstdlib>
#include <functional>
#include <random>
#include <set>
#include <string>
#include <unordered_map>
#include <vector>

#include "orderbook/id_map.hpp"
#include "orderbook/level_bitset.hpp"
#include "orderbook/order_book.hpp"
#include "orderbook/order_flow.hpp"
#include "reference_book.hpp"

using namespace ob;

namespace {

struct TestCase {
  const char* name;
  std::function<void()> fn;
};
std::vector<TestCase>& registry() {
  static std::vector<TestCase> r;
  return r;
}
struct Register {
  Register(const char* n, std::function<void()> f) { registry().push_back({n, std::move(f)}); }
};
int g_failures = 0;

#define TEST(name)                                     \
  static void name();                                  \
  static Register reg_##name(#name, name);             \
  static void name()

#define CHECK(cond)                                                              \
  do {                                                                           \
    if (!(cond)) {                                                               \
      std::fprintf(stderr, "  FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);   \
      ++g_failures;                                                              \
      return;                                                                    \
    }                                                                            \
  } while (0)

#define CHECK_EQ(a, b) CHECK((a) == (b))

OrderBook small_book() {
  OrderBookConfig cfg;
  cfg.min_price = 0;
  cfg.max_price = 1000;
  cfg.expected_orders = 64;
  return OrderBook(cfg);
}

}  // namespace

// ---------------------------------------------------------------- basics

TEST(empty_book_has_no_top_of_book) {
  OrderBook b = small_book();
  CHECK(!b.best_bid());
  CHECK(!b.best_ask());
  CHECK_EQ(b.order_count(), 0u);
}

TEST(non_crossing_orders_rest) {
  OrderBook b = small_book();
  CHECK(b.add_limit(1, Side::Buy, 99, 10).resting == 10);
  CHECK(b.add_limit(2, Side::Sell, 101, 5).resting == 5);
  CHECK_EQ(*b.best_bid(), 99);
  CHECK_EQ(*b.best_ask(), 101);
  CHECK(b.trades().empty());
  CHECK_EQ(b.order_count(), 2u);
}

TEST(price_time_priority_within_level) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 5);
  b.add_limit(2, Side::Sell, 100, 5);
  b.add_limit(3, Side::Sell, 100, 5);
  const ExecResult r = b.add_limit(10, Side::Buy, 100, 7);
  CHECK_EQ(r.filled, 7u);
  CHECK_EQ(r.resting, 0u);
  CHECK_EQ(b.trades().size(), 2u);
  CHECK((b.trades()[0] == Trade{10, 1, 100, 5, Side::Buy}));
  CHECK((b.trades()[1] == Trade{10, 2, 100, 2, Side::Buy}));
  CHECK_EQ(b.volume_at(Side::Sell, 100), 8u);
  CHECK(!b.contains(1));
  CHECK(b.contains(2));
}

TEST(better_price_matches_first_and_trades_at_maker_price) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 102, 5);
  b.add_limit(2, Side::Sell, 101, 5);
  const ExecResult r = b.add_limit(10, Side::Buy, 105, 8);
  CHECK_EQ(r.filled, 8u);
  CHECK((b.trades()[0] == Trade{10, 2, 101, 5, Side::Buy}));
  CHECK((b.trades()[1] == Trade{10, 1, 102, 3, Side::Buy}));
  CHECK_EQ(*b.best_ask(), 102);
}

TEST(sweep_multiple_levels_then_rest_remainder) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 100, 3);
  b.add_limit(2, Side::Buy, 99, 3);
  b.add_limit(3, Side::Buy, 98, 3);
  const ExecResult r = b.add_limit(10, Side::Sell, 99, 10);
  CHECK_EQ(r.filled, 6u);
  CHECK_EQ(r.resting, 4u);
  CHECK_EQ(*b.best_bid(), 98);
  CHECK_EQ(*b.best_ask(), 99);
  CHECK_EQ(b.volume_at(Side::Sell, 99), 4u);
}

TEST(ioc_remainder_is_cancelled) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 5);
  const ExecResult r = b.add_limit(10, Side::Buy, 100, 8, TimeInForce::IOC);
  CHECK_EQ(r.filled, 5u);
  CHECK_EQ(r.resting, 0u);
  CHECK(!b.best_bid());
  CHECK(!b.contains(10));
}

TEST(fok_rejects_when_liquidity_insufficient_and_leaves_book_untouched) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 5);
  b.add_limit(2, Side::Sell, 101, 5);
  const ExecResult r = b.add_limit(10, Side::Buy, 100, 6, TimeInForce::FOK);
  CHECK(r.reject == RejectReason::FokUnfillable);
  CHECK(b.trades().empty());
  CHECK_EQ(b.volume_at(Side::Sell, 100), 5u);
}

TEST(fok_fills_across_levels_when_possible) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 5);
  b.add_limit(2, Side::Sell, 101, 5);
  const ExecResult r = b.add_limit(10, Side::Buy, 101, 10, TimeInForce::FOK);
  CHECK(r.ok());
  CHECK_EQ(r.filled, 10u);
  CHECK(!b.best_ask());
}

TEST(market_order_sweeps_and_drops_remainder) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 100, 4);
  b.add_limit(2, Side::Buy, 50, 4);
  const ExecResult r = b.add_market(10, Side::Sell, 20);
  CHECK_EQ(r.filled, 8u);
  CHECK_EQ(r.resting, 0u);
  CHECK(!b.best_bid());
  CHECK(!b.best_ask());
}

TEST(market_order_on_empty_book_fills_nothing) {
  OrderBook b = small_book();
  const ExecResult r = b.add_market(1, Side::Buy, 10);
  CHECK(r.ok());
  CHECK_EQ(r.filled, 0u);
}

TEST(cancel_removes_order_and_updates_best) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 100, 5);
  b.add_limit(2, Side::Buy, 99, 5);
  CHECK(b.cancel(1));
  CHECK_EQ(*b.best_bid(), 99);
  CHECK(!b.cancel(1));
  CHECK(b.cancel(2));
  CHECK(!b.best_bid());
}

TEST(cancel_middle_of_queue_keeps_fifo_links) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 1);
  b.add_limit(2, Side::Sell, 100, 1);
  b.add_limit(3, Side::Sell, 100, 1);
  CHECK(b.cancel(2));
  b.add_limit(10, Side::Buy, 100, 2);
  CHECK_EQ(b.trades().size(), 2u);
  CHECK_EQ(b.trades()[0].maker, 1u);
  CHECK_EQ(b.trades()[1].maker, 3u);
}

TEST(modify_reduce_keeps_priority) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 10);
  b.add_limit(2, Side::Sell, 100, 10);
  CHECK_EQ(b.modify(1, 100, 4).resting, 4u);
  b.add_limit(10, Side::Buy, 100, 4);
  CHECK_EQ(b.trades().size(), 1u);
  CHECK_EQ(b.trades()[0].maker, 1u);
  CHECK_EQ(b.volume_at(Side::Sell, 100), 10u);
}

TEST(modify_increase_loses_priority) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 100, 5);
  b.add_limit(2, Side::Sell, 100, 5);
  b.modify(1, 100, 6);
  b.add_limit(10, Side::Buy, 100, 5);
  CHECK_EQ(b.trades()[0].maker, 2u);
}

TEST(modify_to_crossing_price_trades) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Sell, 101, 5);
  b.add_limit(2, Side::Buy, 99, 5);
  const ExecResult r = b.modify(2, 101, 5);
  CHECK_EQ(r.filled, 5u);
  CHECK(!b.best_ask());
  CHECK(!b.best_bid());
}

TEST(modify_to_zero_cancels_and_unknown_is_rejected) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 100, 5);
  CHECK(b.modify(1, 100, 0).ok());
  CHECK(!b.contains(1));
  CHECK(b.modify(1, 100, 5).reject == RejectReason::UnknownOrder);
}

TEST(rejects_invalid_input) {
  OrderBook b = small_book();
  CHECK(b.add_limit(1, Side::Buy, 100, 0).reject == RejectReason::InvalidQty);
  CHECK(b.add_limit(1, Side::Buy, -1, 5).reject == RejectReason::InvalidPrice);
  CHECK(b.add_limit(1, Side::Buy, 1001, 5).reject == RejectReason::InvalidPrice);
  CHECK(b.add_limit(1, Side::Buy, 100, 5).ok());
  CHECK(b.add_limit(1, Side::Sell, 200, 5).reject == RejectReason::DuplicateId);
  CHECK(b.add_market(1, Side::Sell, 5).reject == RejectReason::DuplicateId);
}

TEST(prices_at_range_edges) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 0, 5);
  b.add_limit(2, Side::Sell, 1000, 5);
  CHECK_EQ(*b.best_bid(), 0);
  CHECK_EQ(*b.best_ask(), 1000);
  b.add_market(3, Side::Sell, 5);
  b.add_market(4, Side::Buy, 5);
  CHECK(!b.best_bid());
  CHECK(!b.best_ask());
}

TEST(depth_reports_levels_best_first) {
  OrderBook b = small_book();
  b.add_limit(1, Side::Buy, 98, 1);
  b.add_limit(2, Side::Buy, 100, 2);
  b.add_limit(3, Side::Buy, 100, 3);
  b.add_limit(4, Side::Buy, 3, 4);
  const auto d = b.depth(Side::Buy, 10);
  CHECK_EQ(d.size(), 3u);
  CHECK((d[0] == std::pair<Price, std::uint64_t>{100, 5}));
  CHECK((d[1] == std::pair<Price, std::uint64_t>{98, 1}));
  CHECK((d[2] == std::pair<Price, std::uint64_t>{3, 4}));
}

// ---------------------------------------------------------------- data structures

TEST(level_bitset_matches_std_set) {
  std::mt19937_64 rng(7);
  for (std::size_t n : {1u, 63u, 64u, 65u, 4095u, 4096u, 4097u, 70000u}) {
    LevelBitset bits(n);
    std::set<std::size_t> ref;
    for (int op = 0; op < 20000; ++op) {
      const std::size_t i = rng() % n;
      if (rng() % 2) {
        bits.set(i);
        ref.insert(i);
      } else {
        bits.clear(i);
        ref.erase(i);
      }
      const std::size_t q = rng() % n;
      auto nx = ref.lower_bound(q);
      const std::size_t want_next = nx == ref.end() ? LevelBitset::npos : *nx;
      auto pv = ref.upper_bound(q);
      const std::size_t want_prev = pv == ref.begin() ? LevelBitset::npos : *std::prev(pv);
      CHECK_EQ(bits.find_next(q), want_next);
      CHECK_EQ(bits.find_prev(q), want_prev);
    }
  }
}

TEST(id_map_matches_unordered_map_under_churn) {
  std::mt19937_64 rng(11);
  IdMap m(4);  // start tiny to exercise growth
  std::unordered_map<std::uint64_t, std::uint32_t> ref;
  for (int op = 0; op < 300000; ++op) {
    const std::uint64_t key = rng() % 5000;  // small key space -> long probe runs + erases
    const int action = static_cast<int>(rng() % 3);
    if (action == 0) {
      const std::uint32_t v = static_cast<std::uint32_t>(rng());
      CHECK_EQ(m.insert(key, v), ref.emplace(key, v).second);
    } else if (action == 1) {
      CHECK_EQ(m.erase(key), ref.erase(key) == 1);
    } else {
      const std::uint32_t* got = m.find(key);
      auto it = ref.find(key);
      CHECK_EQ(got != nullptr, it != ref.end());
      if (got) CHECK_EQ(*got, it->second);
    }
    CHECK_EQ(m.size(), ref.size());
  }
}

// ---------------------------------------------------------------- differential

static void run_differential(const FlowConfig& cfg) {
  OrderBookConfig bc;
  bc.min_price = cfg.min_price;
  bc.max_price = cfg.max_price;
  bc.expected_orders = 1024;  // small on purpose: forces pool + map growth
  OrderBook book(bc);
  test::ReferenceBook ref(cfg.min_price, cfg.max_price);

  const auto events = generate_flow(cfg);
  for (std::size_t i = 0; i < events.size(); ++i) {
    const Event& e = events[i];
    book.clear_trades();
    ref.trades.clear();
    const ExecResult got = apply(book, e);
    ExecResult want;
    switch (e.type) {
      case EventType::Limit: want = ref.add_limit(e.id, e.side, e.price, e.qty, e.tif); break;
      case EventType::Market: want = ref.add_market(e.id, e.side, e.qty); break;
      case EventType::Cancel:
        if (!ref.cancel(e.id)) want.reject = RejectReason::UnknownOrder;
        break;
      case EventType::Modify: want = ref.modify(e.id, e.price, e.qty); break;
    }
    if (!(got == want) || book.trades() != ref.trades || book.best_bid() != ref.best_bid() ||
        book.best_ask() != ref.best_ask() || book.order_count() != ref.order_count()) {
      std::fprintf(stderr, "  divergence at event %zu (%s id=%llu) seed=%llu\n", i, to_string(e.type),
                   static_cast<unsigned long long>(e.id), static_cast<unsigned long long>(cfg.seed));
      ++g_failures;
      return;
    }
  }
  CHECK(book.depth(Side::Buy, SIZE_MAX) == ref.depth(Side::Buy));
  CHECK(book.depth(Side::Sell, SIZE_MAX) == ref.depth(Side::Sell));
}

TEST(differential_narrow_price_range) {
  // ~300 ticks: the book constantly empties and refills levels, crossing
  // 64-bit word boundaries in the bitset.
  for (std::uint64_t seed = 1; seed <= 6; ++seed) {
    FlowConfig cfg;
    cfg.seed = seed;
    cfg.num_events = 150000;
    cfg.min_price = 0;
    cfg.max_price = 300;
    cfg.start_mid = 150;
    cfg.p_mid_move = 0.05;
    run_differential(cfg);
  }
}

TEST(differential_aggressive_flow) {
  FlowConfig cfg;
  cfg.seed = 99;
  cfg.num_events = 200000;
  cfg.p_aggressive = 0.45;
  cfg.p_fok = 0.15;
  cfg.p_ioc = 0.15;
  run_differential(cfg);
}

TEST(differential_stale_cancels) {
  // Cancels/modifies aimed at orders that may already be gone: exercises the
  // UnknownOrder paths and id reuse checks.
  FlowConfig cfg;
  cfg.seed = 7;
  cfg.num_events = 200000;
  cfg.realistic_cancels = false;
  cfg.min_price = 0;
  cfg.max_price = 500;
  cfg.start_mid = 250;
  run_differential(cfg);
}

TEST(differential_default_flow) {
  FlowConfig cfg;
  cfg.seed = 2026;
  cfg.num_events = 300000;
  run_differential(cfg);
}

TEST(csv_round_trip) {
  FlowConfig cfg;
  cfg.num_events = 2000;
  const auto events = generate_flow(cfg);
  const std::string path = "build/test_events.csv";
  write_events_csv(path, events);
  CHECK(read_events_csv(path) == events);
  std::remove(path.c_str());
}

int main() {
  int failed_tests = 0;
  for (const TestCase& t : registry()) {
    const int before = g_failures;
    t.fn();
    const bool ok = g_failures == before;
    if (!ok) ++failed_tests;
    std::printf("[%s] %s\n", ok ? " OK " : "FAIL", t.name);
  }
  std::printf("\n%zu tests, %d failed\n", registry().size(), failed_tests);
  return failed_tests == 0 ? EXIT_SUCCESS : EXIT_FAILURE;
}
