// Throughput and latency benchmark.
//
//   bin/obbench [--events N] [--seed S] [--runs R] [--csv out.csv]
//
// 1. Generates N synthetic events up front (generation is not timed).
// 2. Throughput: replays all events through a fresh book R times, timing the
//    whole loop, and reports the median run.
// 3. Latency: replays once more, timing every event individually, and
//    reports p50/p90/p99/p99.9/max overall and per event type.

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <limits>
#include <optional>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"
#include "orderbook/order_flow.hpp"

using namespace ob;
using Clock = std::chrono::steady_clock;

namespace {

struct Args {
  std::size_t events = 5'000'000;
  std::uint64_t seed = 42;
  int runs = 5;
  std::string csv;
};

Args parse(int argc, char** argv) {
  Args a;
  for (int i = 1; i < argc; ++i) {
    auto next = [&](const char* flag) -> const char* {
      if (i + 1 >= argc) {
        std::fprintf(stderr, "%s needs a value\n", flag);
        std::exit(2);
      }
      return argv[++i];
    };
    if (!std::strcmp(argv[i], "--events")) a.events = std::strtoull(next("--events"), nullptr, 10);
    else if (!std::strcmp(argv[i], "--seed")) a.seed = std::strtoull(next("--seed"), nullptr, 10);
    else if (!std::strcmp(argv[i], "--runs")) a.runs = std::atoi(next("--runs"));
    else if (!std::strcmp(argv[i], "--csv")) a.csv = next("--csv");
    else {
      std::fprintf(stderr, "usage: %s [--events N] [--seed S] [--runs R] [--csv out.csv]\n", argv[0]);
      std::exit(2);
    }
  }
  return a;
}

std::uint64_t now_ns() {
  return static_cast<std::uint64_t>(
      std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count());
}

struct Pct {
  double p50, p90, p99, p999, max, mean;
};

Pct percentiles(std::vector<std::uint32_t> v) {
  if (v.empty()) return {0, 0, 0, 0, 0, 0};
  std::sort(v.begin(), v.end());
  auto at = [&](double q) { return static_cast<double>(v[std::min(v.size() - 1, static_cast<std::size_t>(q * v.size()))]); };
  double sum = 0;
  for (auto x : v) sum += x;
  return {at(0.50), at(0.90), at(0.99), at(0.999), static_cast<double>(v.back()), sum / v.size()};
}

// Size the pool and id map for the expected resting depth, not the number of
// events: an oversized, sparse hash table spreads lookups across hundreds of
// MB and turns every cancel into a cache miss. Both structures grow if needed.
OrderBookConfig book_config(const FlowConfig& fc) {
  OrderBookConfig c;
  c.expected_orders = std::max<std::size_t>(1024, fc.target_resting * 4);
  return c;
}

}  // namespace

int main(int argc, char** argv) {
  const Args args = parse(argc, argv);

  FlowConfig fc;
  fc.seed = args.seed;
  fc.num_events = args.events;
  std::printf("Generating %zu events (seed %llu)...\n", args.events, static_cast<unsigned long long>(args.seed));
  const std::vector<Event> events = generate_flow(fc);

  std::size_t by_type[4] = {};
  for (const Event& e : events) ++by_type[static_cast<int>(e.type)];

  // ---------------------------------------------------------------- throughput
  std::vector<double> rates;
  std::uint64_t sink = 0;
  for (int run = 0; run < args.runs; ++run) {
    OrderBook book(book_config(fc));
    const std::uint64_t t0 = now_ns();
    for (const Event& e : events) {
      const ExecResult r = apply(book, e);
      sink += r.filled;
      book.clear_trades();
    }
    const std::uint64_t t1 = now_ns();
    rates.push_back(static_cast<double>(events.size()) / (static_cast<double>(t1 - t0) / 1e9));
  }
  std::sort(rates.begin(), rates.end());

  // ---------------------------------------------------------------- latency
  // Timer granularity matters for sub-microsecond work, so measure it.
  std::vector<std::uint32_t> timer_cost(100000);
  for (auto& t : timer_cost) {
    const std::uint64_t a = now_ns();
    const std::uint64_t b = now_ns();
    t = static_cast<std::uint32_t>(b - a);
  }
  std::sort(timer_cost.begin(), timer_cost.end());
  std::uint32_t tick = 0;
  for (auto t : timer_cost)
    if (t > 0) {
      tick = t;
      break;
    }

  std::vector<std::uint32_t> lat(events.size());
  OrderBook book(book_config(fc));
  std::size_t trades = 0, rejects = 0, cancel_misses = 0, touch_changes = 0;
  std::uint64_t volume = 0;
  std::optional<Price> prev_bid, prev_ask;
  Price lo_bid = std::numeric_limits<Price>::max(), hi_bid = std::numeric_limits<Price>::min();
  for (std::size_t i = 0; i < events.size(); ++i) {
    const std::uint64_t t0 = now_ns();
    const ExecResult r = apply(book, events[i]);
    const std::uint64_t t1 = now_ns();
    lat[i] = static_cast<std::uint32_t>(std::min<std::uint64_t>(t1 - t0, UINT32_MAX));
    sink += r.filled;
    volume += r.filled;
    trades += book.trades().size();
    if (!r.ok()) {
      ++rejects;
      if (events[i].type == EventType::Cancel) ++cancel_misses;
    }
    book.clear_trades();

    // Realism stats (outside the timed window): how often the touch moves.
    const auto bid = book.best_bid(), ask = book.best_ask();
    if (bid != prev_bid || ask != prev_ask) ++touch_changes;
    prev_bid = bid;
    prev_ask = ask;
    if (bid) {
      lo_bid = std::min(lo_bid, *bid);
      hi_bid = std::max(hi_bid, *bid);
    }
  }

  std::vector<std::uint32_t> per_type[4];
  for (std::size_t i = 0; i < events.size(); ++i) per_type[static_cast<int>(events[i].type)].push_back(lat[i]);

  // ---------------------------------------------------------------- report
  std::printf("\nEvent mix: %zu limit, %zu market, %zu cancel, %zu modify\n", by_type[0], by_type[1], by_type[2],
              by_type[3]);
  std::printf("Result:    %zu trades, %llu lots filled, %zu rejects (%zu cancels of already-filled orders)\n", trades,
              static_cast<unsigned long long>(volume), rejects, cancel_misses);
  std::printf("Final book: %zu resting orders, best bid %lld / best ask %lld\n", book.order_count(),
              static_cast<long long>(book.best_bid().value_or(-1)), static_cast<long long>(book.best_ask().value_or(-1)));
  std::printf("Price action: best bid/ask changed on %.1f%% of events; best bid ranged %lld..%lld\n",
              100.0 * static_cast<double>(touch_changes) / static_cast<double>(events.size()),
              static_cast<long long>(lo_bid), static_cast<long long>(hi_bid));

  std::printf("\nThroughput (%d runs, timed loop, no per-event timing):\n", args.runs);
  std::printf("  median %.2f M events/s   best %.2f M events/s   (%.1f ns/event avg at median)\n",
              rates[rates.size() / 2] / 1e6, rates.back() / 1e6, 1e9 / rates[rates.size() / 2]);

  std::printf("\nPer-event latency in ns (includes timer overhead; timer tick ~%u ns, back-to-back p50 %u ns):\n", tick,
              timer_cost[timer_cost.size() / 2]);
  std::printf("  %-8s %10s %8s %8s %8s %8s %10s %8s\n", "type", "count", "p50", "p90", "p99", "p99.9", "max", "mean");
  auto row = [](const char* name, const std::vector<std::uint32_t>& v) {
    const Pct p = percentiles(v);
    std::printf("  %-8s %10zu %8.0f %8.0f %8.0f %8.0f %10.0f %8.1f\n", name, v.size(), p.p50, p.p90, p.p99, p.p999, p.max,
                p.mean);
  };
  row("ALL", lat);
  for (int t = 0; t < 4; ++t) row(to_string(static_cast<EventType>(t)), per_type[t]);

  if (!args.csv.empty()) {
    std::ofstream out(args.csv);
    out << "type,count,p50_ns,p90_ns,p99_ns,p999_ns,max_ns,mean_ns\n";
    auto line = [&](const char* name, const std::vector<std::uint32_t>& v) {
      const Pct p = percentiles(v);
      out << name << ',' << v.size() << ',' << p.p50 << ',' << p.p90 << ',' << p.p99 << ',' << p.p999 << ',' << p.max
          << ',' << p.mean << '\n';
    };
    line("ALL", lat);
    for (int t = 0; t < 4; ++t) line(to_string(static_cast<EventType>(t)), per_type[t]);
    out << "throughput_median_eps," << rates[rates.size() / 2] << ",,,,,,\n";
    std::printf("\nWrote %s\n", args.csv.c_str());
  }

  if (sink == 42) std::printf(" ");  // keep the work observable to the optimizer
  return 0;
}
