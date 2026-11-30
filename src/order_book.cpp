#include "orderbook/order_book.hpp"

#include <algorithm>
#include <stdexcept>

namespace ob {

namespace {
ExecResult rejected(RejectReason r) {
  ExecResult res;
  res.reject = r;
  return res;
}
}  // namespace

OrderBook::OrderBook(const OrderBookConfig& cfg)
    : min_price_(cfg.min_price),
      max_price_(cfg.max_price),
      bids_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1)),
      asks_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1)),
      bid_bits_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1)),
      ask_bits_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1)),
      ids_(cfg.expected_orders) {
  if (cfg.max_price < cfg.min_price) throw std::invalid_argument("max_price < min_price");
  nodes_.reserve(cfg.expected_orders);
  free_.reserve(cfg.expected_orders);
  trades_.reserve(1024);
}

std::uint32_t OrderBook::alloc_node() {
  if (!free_.empty()) {
    const std::uint32_t n = free_.back();
    free_.pop_back();
    return n;
  }
  nodes_.emplace_back();
  return static_cast<std::uint32_t>(nodes_.size() - 1);
}

template <bool IsBuy>
Qty OrderBook::match(OrderId taker, std::size_t limit_idx, Qty qty) {
  std::vector<Level>& levels = IsBuy ? asks_ : bids_;
  LevelBitset& bits = IsBuy ? ask_bits_ : bid_bits_;
  std::size_t& best = IsBuy ? best_ask_ : best_bid_;
  const Side taker_side = IsBuy ? Side::Buy : Side::Sell;

  Qty filled = 0;
  while (qty > 0 && best != kNone && (IsBuy ? best <= limit_idx : best >= limit_idx)) {
    Level& lvl = levels[best];
    const Price px = price_of(best);
    std::uint32_t n = lvl.head;
    while (qty > 0 && n != kNil) {
      Node& maker = nodes_[n];
      const Qty q = std::min(qty, maker.qty);
      trades_.push_back(Trade{taker, maker.id, px, q, taker_side});
      qty -= q;
      filled += q;
      maker.qty -= q;
      lvl.total -= q;
      if (maker.qty == 0) {
        const std::uint32_t next = maker.next;
        lvl.head = next;
        if (next != kNil) {
          nodes_[next].prev = kNil;
        } else {
          lvl.tail = kNil;
        }
        --lvl.count;
        ids_.erase(maker.id);
        free_node(n);
        n = next;
      }
    }
    if (lvl.count == 0) {
      bits.clear(best);
      best = IsBuy ? bits.find_next(best) : bits.find_prev(best);
    }
  }
  return filled;
}

template <bool IsBuy>
bool OrderBook::can_fill(std::size_t limit_idx, Qty qty) const {
  const std::vector<Level>& levels = IsBuy ? asks_ : bids_;
  const LevelBitset& bits = IsBuy ? ask_bits_ : bid_bits_;
  std::uint64_t need = qty;
  std::size_t i = IsBuy ? best_ask_ : best_bid_;
  while (i != kNone && (IsBuy ? i <= limit_idx : i >= limit_idx)) {
    const std::uint64_t avail = levels[i].total;
    if (avail >= need) return true;
    need -= avail;
    if constexpr (IsBuy) {
      i = bits.find_next(i + 1);
    } else {
      if (i == 0) break;
      i = bits.find_prev(i - 1);
    }
  }
  return false;
}

void OrderBook::rest(OrderId id, Side side, std::size_t idx, Qty qty) {
  const std::uint32_t n = alloc_node();
  Level& lvl = (side == Side::Buy ? bids_ : asks_)[idx];
  nodes_[n] = Node{id, qty, static_cast<std::uint32_t>(idx), lvl.tail, kNil, side};
  if (lvl.tail != kNil) {
    nodes_[lvl.tail].next = n;
  } else {
    lvl.head = n;
  }
  lvl.tail = n;
  lvl.total += qty;
  ++lvl.count;
  ids_.insert(id, n);

  if (side == Side::Buy) {
    if (lvl.count == 1) bid_bits_.set(idx);
    if (best_bid_ == kNone || idx > best_bid_) best_bid_ = idx;
  } else {
    if (lvl.count == 1) ask_bits_.set(idx);
    if (best_ask_ == kNone || idx < best_ask_) best_ask_ = idx;
  }
}

void OrderBook::remove_node(std::uint32_t n) {
  const Node node = nodes_[n];
  const bool buy = node.side == Side::Buy;
  Level& lvl = (buy ? bids_ : asks_)[node.level];
  if (node.prev != kNil) {
    nodes_[node.prev].next = node.next;
  } else {
    lvl.head = node.next;
  }
  if (node.next != kNil) {
    nodes_[node.next].prev = node.prev;
  } else {
    lvl.tail = node.prev;
  }
  lvl.total -= node.qty;
  --lvl.count;
  if (lvl.count == 0) {
    if (buy) {
      bid_bits_.clear(node.level);
      if (best_bid_ == node.level) best_bid_ = bid_bits_.find_prev(node.level);
    } else {
      ask_bits_.clear(node.level);
      if (best_ask_ == node.level) best_ask_ = ask_bits_.find_next(node.level);
    }
  }
  free_node(n);
}

ExecResult OrderBook::add_limit(OrderId id, Side side, Price price, Qty qty, TimeInForce tif) {
  if (qty == 0) return rejected(RejectReason::InvalidQty);
  if (!valid_price(price)) return rejected(RejectReason::InvalidPrice);
  if (ids_.contains(id)) return rejected(RejectReason::DuplicateId);

  const std::size_t idx = index_of(price);
  const bool buy = side == Side::Buy;
  if (tif == TimeInForce::FOK && !(buy ? can_fill<true>(idx, qty) : can_fill<false>(idx, qty)))
    return rejected(RejectReason::FokUnfillable);

  ExecResult res;
  res.filled = buy ? match<true>(id, idx, qty) : match<false>(id, idx, qty);
  const Qty remaining = qty - res.filled;
  if (remaining > 0 && tif == TimeInForce::GTC) {
    rest(id, side, idx, remaining);
    res.resting = remaining;
  }
  return res;
}

ExecResult OrderBook::add_market(OrderId id, Side side, Qty qty) {
  if (qty == 0) return rejected(RejectReason::InvalidQty);
  if (ids_.contains(id)) return rejected(RejectReason::DuplicateId);
  ExecResult res;
  res.filled = side == Side::Buy ? match<true>(id, bids_.size() - 1, qty) : match<false>(id, 0, qty);
  return res;
}

bool OrderBook::cancel(OrderId id) {
  const std::uint32_t* slot = ids_.find(id);
  if (!slot) return false;
  const std::uint32_t n = *slot;
  ids_.erase(id);
  remove_node(n);
  return true;
}

ExecResult OrderBook::modify(OrderId id, Price new_price, Qty new_qty) {
  const std::uint32_t* slot = ids_.find(id);
  if (!slot) return rejected(RejectReason::UnknownOrder);
  const std::uint32_t n = *slot;
  if (new_qty == 0) {
    cancel(id);
    return ExecResult{};
  }
  if (!valid_price(new_price)) return rejected(RejectReason::InvalidPrice);

  Node& node = nodes_[n];
  if (index_of(new_price) == node.level && new_qty <= node.qty) {
    Level& lvl = (node.side == Side::Buy ? bids_ : asks_)[node.level];
    lvl.total -= node.qty - new_qty;
    node.qty = new_qty;
    ExecResult res;
    res.resting = new_qty;
    return res;
  }

  const Side side = node.side;
  cancel(id);
  return add_limit(id, side, new_price, new_qty, TimeInForce::GTC);
}

std::optional<Price> OrderBook::best_bid() const {
  if (best_bid_ == kNone) return std::nullopt;
  return price_of(best_bid_);
}

std::optional<Price> OrderBook::best_ask() const {
  if (best_ask_ == kNone) return std::nullopt;
  return price_of(best_ask_);
}

std::uint64_t OrderBook::volume_at(Side side, Price price) const {
  if (!valid_price(price)) return 0;
  return (side == Side::Buy ? bids_ : asks_)[index_of(price)].total;
}

std::vector<std::pair<Price, std::uint64_t>> OrderBook::depth(Side side, std::size_t max_levels) const {
  std::vector<std::pair<Price, std::uint64_t>> out;
  if (side == Side::Buy) {
    std::size_t i = best_bid_;
    while (i != kNone && out.size() < max_levels) {
      out.emplace_back(price_of(i), bids_[i].total);
      if (i == 0) break;
      i = bid_bits_.find_prev(i - 1);
    }
  } else {
    std::size_t i = best_ask_;
    while (i != kNone && out.size() < max_levels) {
      out.emplace_back(price_of(i), asks_[i].total);
      i = ask_bits_.find_next(i + 1);
    }
  }
  return out;
}

}  // namespace ob
