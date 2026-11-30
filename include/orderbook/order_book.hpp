#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

#include "orderbook/id_map.hpp"
#include "orderbook/level_bitset.hpp"
#include "orderbook/types.hpp"

namespace ob {

struct OrderBookConfig {
  Price min_price = 0;
  Price max_price = 65535;  // inclusive
  std::size_t expected_orders = 1 << 20;
};

// Single-instrument limit order book with price-time priority matching.
//
// Layout:
//  * One Level per price tick per side, stored in a flat array indexed by
//    (price - min_price). Each level holds a FIFO of resting orders as an
//    intrusive doubly linked list of pool indices.
//  * A two-level bitset per side records non-empty levels, so the next best
//    price after a level empties is found in O(1)-ish time.
//  * Orders live in a pre-reserved pool with a free list, and an
//    open-addressing hash map resolves order id -> pool slot for cancels and
//    modifies. After warm-up the hot path does not allocate (other than the
//    trade log, which callers clear between events).
class OrderBook {
 public:
  explicit OrderBook(const OrderBookConfig& cfg = {});

  // Limit order. Crosses the spread first; any remainder rests (GTC) or is
  // cancelled (IOC). FOK orders execute fully or are rejected untouched.
  ExecResult add_limit(OrderId id, Side side, Price price, Qty qty,
                       TimeInForce tif = TimeInForce::GTC);

  // Market order: sweeps the opposite side; any unfilled remainder is dropped.
  ExecResult add_market(OrderId id, Side side, Qty qty);

  bool cancel(OrderId id);

  // Quantity decrease at the same price keeps time priority. Any price change
  // or quantity increase is cancel-replace and the order goes to the back of
  // the queue (and may trade if the new price crosses). new_qty == 0 cancels.
  ExecResult modify(OrderId id, Price new_price, Qty new_qty);

  std::optional<Price> best_bid() const;
  std::optional<Price> best_ask() const;
  std::uint64_t volume_at(Side side, Price price) const;
  // (price, total qty) for up to max_levels levels, best first.
  std::vector<std::pair<Price, std::uint64_t>> depth(Side side, std::size_t max_levels) const;

  std::size_t order_count() const { return ids_.size(); }
  bool contains(OrderId id) const { return ids_.contains(id); }

  const std::vector<Trade>& trades() const { return trades_; }
  void clear_trades() { trades_.clear(); }

  Price min_price() const { return min_price_; }
  Price max_price() const { return max_price_; }

 private:
  static constexpr std::uint32_t kNil = UINT32_MAX;
  static constexpr std::size_t kNone = LevelBitset::npos;

  struct Node {
    OrderId id;
    Qty qty;
    std::uint32_t level;
    std::uint32_t prev;
    std::uint32_t next;
    Side side;
  };

  struct Level {
    std::uint32_t head = kNil;
    std::uint32_t tail = kNil;
    std::uint32_t count = 0;
    std::uint64_t total = 0;
  };

  std::size_t index_of(Price p) const { return static_cast<std::size_t>(p - min_price_); }
  Price price_of(std::size_t idx) const { return min_price_ + static_cast<Price>(idx); }
  bool valid_price(Price p) const { return p >= min_price_ && p <= max_price_; }

  template <bool IsBuy>
  Qty match(OrderId taker, std::size_t limit_idx, Qty qty);
  template <bool IsBuy>
  bool can_fill(std::size_t limit_idx, Qty qty) const;

  void rest(OrderId id, Side side, std::size_t idx, Qty qty);
  void remove_node(std::uint32_t n);
  std::uint32_t alloc_node();
  void free_node(std::uint32_t n) { free_.push_back(n); }

  Price min_price_;
  Price max_price_;
  std::vector<Level> bids_;
  std::vector<Level> asks_;
  LevelBitset bid_bits_;
  LevelBitset ask_bits_;
  std::size_t best_bid_ = kNone;
  std::size_t best_ask_ = kNone;

  std::vector<Node> nodes_;
  std::vector<std::uint32_t> free_;
  IdMap ids_;
  std::vector<Trade> trades_;
};

}  // namespace ob
