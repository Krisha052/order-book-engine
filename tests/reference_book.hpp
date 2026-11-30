#pragma once

// Deliberately simple reference implementation (std::map + std::list) with the
// same semantics as ob::OrderBook. Used only by the differential tests: if the
// optimized engine and this one ever disagree on a fill, a trade, or the top
// of book, the optimized engine has a bug.

#include <algorithm>
#include <iterator>
#include <list>
#include <map>
#include <optional>
#include <unordered_map>
#include <vector>

#include "orderbook/types.hpp"

namespace ob::test {

class ReferenceBook {
 public:
  ReferenceBook(Price min_price, Price max_price) : min_(min_price), max_(max_price) {}

  ExecResult add_limit(OrderId id, Side side, Price price, Qty qty, TimeInForce tif) {
    if (qty == 0) return reject(RejectReason::InvalidQty);
    if (price < min_ || price > max_) return reject(RejectReason::InvalidPrice);
    if (index_.count(id)) return reject(RejectReason::DuplicateId);
    if (tif == TimeInForce::FOK && available(side, price) < qty) return reject(RejectReason::FokUnfillable);
    ExecResult r;
    r.filled = match(id, side, price, qty);
    const Qty rem = qty - r.filled;
    if (rem > 0 && tif == TimeInForce::GTC) {
      auto& lst = (side == Side::Buy ? bids_ : asks_)[price];
      lst.push_back({id, rem});
      index_[id] = Loc{side, price, std::prev(lst.end())};
      r.resting = rem;
    }
    return r;
  }

  ExecResult add_market(OrderId id, Side side, Qty qty) {
    if (qty == 0) return reject(RejectReason::InvalidQty);
    if (index_.count(id)) return reject(RejectReason::DuplicateId);
    ExecResult r;
    r.filled = match(id, side, side == Side::Buy ? max_ : min_, qty);
    return r;
  }

  bool cancel(OrderId id) {
    auto it = index_.find(id);
    if (it == index_.end()) return false;
    auto& book = it->second.side == Side::Buy ? bids_ : asks_;
    auto lvl = book.find(it->second.price);
    lvl->second.erase(it->second.it);
    if (lvl->second.empty()) book.erase(lvl);
    index_.erase(it);
    return true;
  }

  ExecResult modify(OrderId id, Price new_price, Qty new_qty) {
    auto it = index_.find(id);
    if (it == index_.end()) return reject(RejectReason::UnknownOrder);
    if (new_qty == 0) {
      cancel(id);
      return ExecResult{};
    }
    if (new_price < min_ || new_price > max_) return reject(RejectReason::InvalidPrice);
    if (new_price == it->second.price && new_qty <= it->second.it->qty) {
      it->second.it->qty = new_qty;
      ExecResult r;
      r.resting = new_qty;
      return r;
    }
    const Side side = it->second.side;
    cancel(id);
    return add_limit(id, side, new_price, new_qty, TimeInForce::GTC);
  }

  std::optional<Price> best_bid() const {
    if (bids_.empty()) return std::nullopt;
    return bids_.rbegin()->first;
  }
  std::optional<Price> best_ask() const {
    if (asks_.empty()) return std::nullopt;
    return asks_.begin()->first;
  }
  std::size_t order_count() const { return index_.size(); }

  std::vector<std::pair<Price, std::uint64_t>> depth(Side side) const {
    std::vector<std::pair<Price, std::uint64_t>> out;
    auto sum = [](const std::list<O>& l) {
      std::uint64_t s = 0;
      for (const O& o : l) s += o.qty;
      return s;
    };
    if (side == Side::Buy) {
      for (auto it = bids_.rbegin(); it != bids_.rend(); ++it) out.emplace_back(it->first, sum(it->second));
    } else {
      for (const auto& [p, l] : asks_) out.emplace_back(p, sum(l));
    }
    return out;
  }

  std::vector<Trade> trades;

 private:
  struct O {
    OrderId id;
    Qty qty;
  };
  struct Loc {
    Side side;
    Price price;
    std::list<O>::iterator it;
  };

  static ExecResult reject(RejectReason r) {
    ExecResult e;
    e.reject = r;
    return e;
  }

  std::uint64_t available(Side taker_side, Price limit) const {
    std::uint64_t total = 0;
    if (taker_side == Side::Buy) {
      for (const auto& [p, l] : asks_) {
        if (p > limit) break;
        for (const O& o : l) total += o.qty;
      }
    } else {
      for (auto it = bids_.rbegin(); it != bids_.rend() && it->first >= limit; ++it)
        for (const O& o : it->second) total += o.qty;
    }
    return total;
  }

  Qty match(OrderId taker, Side side, Price limit, Qty qty) {
    Qty filled = 0;
    while (qty > 0) {
      std::map<Price, std::list<O>>::iterator lvl;
      if (side == Side::Buy) {
        if (asks_.empty() || asks_.begin()->first > limit) break;
        lvl = asks_.begin();
      } else {
        if (bids_.empty() || std::prev(bids_.end())->first < limit) break;
        lvl = std::prev(bids_.end());
      }
      auto& lst = lvl->second;
      while (qty > 0 && !lst.empty()) {
        O& m = lst.front();
        const Qty q = std::min(qty, m.qty);
        trades.push_back(Trade{taker, m.id, lvl->first, q, side});
        qty -= q;
        filled += q;
        m.qty -= q;
        if (m.qty == 0) {
          index_.erase(m.id);
          lst.pop_front();
        }
      }
      if (lst.empty()) (side == Side::Buy ? asks_ : bids_).erase(lvl);
    }
    return filled;
  }

  Price min_, max_;
  std::map<Price, std::list<O>> bids_, asks_;
  std::unordered_map<OrderId, Loc> index_;
};

}  // namespace ob::test
