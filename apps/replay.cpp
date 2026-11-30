// Replay an order-flow CSV through the engine.
//
//   bin/obreplay <events.csv> [--trades trades.csv] [--depth N]
//
// Prints a run summary and the final top-of-book ladder; optionally writes
// every trade (taker, maker, price, qty, taker side) to a CSV.

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>

#include "orderbook/order_book.hpp"
#include "orderbook/order_flow.hpp"

using namespace ob;

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <events.csv> [--trades trades.csv] [--depth N]\n", argv[0]);
    return 2;
  }
  const std::string in = argv[1];
  std::string trades_path;
  std::size_t depth = 5;
  for (int i = 2; i + 1 < argc; i += 2) {
    if (!std::strcmp(argv[i], "--trades")) trades_path = argv[i + 1];
    else if (!std::strcmp(argv[i], "--depth")) depth = std::strtoull(argv[i + 1], nullptr, 10);
    else {
      std::fprintf(stderr, "unknown flag %s\n", argv[i]);
      return 2;
    }
  }

  const auto events = read_events_csv(in);
  OrderBookConfig cfg;
  cfg.expected_orders = 1 << 16;  // resting depth, not event count; grows if needed
  OrderBook book(cfg);

  std::ofstream tout;
  if (!trades_path.empty()) {
    tout.open(trades_path);
    tout << "event,taker,maker,price,qty,taker_side\n";
  }

  std::size_t trades = 0, rejects = 0;
  std::uint64_t volume = 0;
  const auto t0 = std::chrono::steady_clock::now();
  for (std::size_t i = 0; i < events.size(); ++i) {
    const ExecResult r = apply(book, events[i]);
    if (!r.ok()) ++rejects;
    volume += r.filled;
    trades += book.trades().size();
    if (tout.is_open()) {
      for (const Trade& t : book.trades())
        tout << i << ',' << t.taker << ',' << t.maker << ',' << t.price << ',' << t.qty << ',' << to_string(t.taker_side)
             << '\n';
    }
    book.clear_trades();
  }
  const double secs = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

  std::printf("Replayed %zu events in %.3f s (%.2f M events/s, including trade output)\n", events.size(), secs,
              events.size() / secs / 1e6);
  std::printf("%zu trades, %llu lots filled, %zu rejects, %zu orders resting\n\n", trades,
              static_cast<unsigned long long>(volume), rejects, book.order_count());

  const auto asks = book.depth(Side::Sell, depth);
  const auto bids = book.depth(Side::Buy, depth);
  std::printf("%10s | %-8s | %10s\n", "bid qty", " price", "ask qty");
  for (auto it = asks.rbegin(); it != asks.rend(); ++it)
    std::printf("%10s | %8lld | %10llu\n", "", static_cast<long long>(it->first), static_cast<unsigned long long>(it->second));
  for (const auto& [p, q] : bids)
    std::printf("%10llu | %8lld | %10s\n", static_cast<unsigned long long>(q), static_cast<long long>(p), "");
  if (tout.is_open()) std::printf("\nWrote trades to %s\n", trades_path.c_str());
  return 0;
}
