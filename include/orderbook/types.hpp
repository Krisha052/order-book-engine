#pragma once

#include <cstdint>

namespace ob {

using OrderId = std::uint64_t;
using Price = std::int64_t;  // integer ticks; no floating point in the matching path
using Qty = std::uint32_t;

enum class Side : std::uint8_t { Buy, Sell };

enum class TimeInForce : std::uint8_t {
  GTC,  // good-till-cancel: any unfilled remainder rests on the book
  IOC,  // immediate-or-cancel: fill what is possible, cancel the remainder
  FOK,  // fill-or-kill: fill the whole quantity immediately or do nothing
};

enum class RejectReason : std::uint8_t {
  None,
  InvalidQty,
  InvalidPrice,
  DuplicateId,
  UnknownOrder,
  FokUnfillable,
};

struct Trade {
  OrderId taker;
  OrderId maker;
  Price price;  // always the resting (maker) order's price
  Qty qty;
  Side taker_side;

  bool operator==(const Trade&) const = default;
};

struct ExecResult {
  Qty filled = 0;   // quantity executed immediately
  Qty resting = 0;  // quantity left on the book
  RejectReason reject = RejectReason::None;

  bool ok() const { return reject == RejectReason::None; }
  bool operator==(const ExecResult&) const = default;
};

inline const char* to_string(Side s) { return s == Side::Buy ? "BUY" : "SELL"; }

inline const char* to_string(TimeInForce t) {
  switch (t) {
    case TimeInForce::GTC: return "GTC";
    case TimeInForce::IOC: return "IOC";
    case TimeInForce::FOK: return "FOK";
  }
  return "?";
}

inline const char* to_string(RejectReason r) {
  switch (r) {
    case RejectReason::None: return "None";
    case RejectReason::InvalidQty: return "InvalidQty";
    case RejectReason::InvalidPrice: return "InvalidPrice";
    case RejectReason::DuplicateId: return "DuplicateId";
    case RejectReason::UnknownOrder: return "UnknownOrder";
    case RejectReason::FokUnfillable: return "FokUnfillable";
  }
  return "?";
}

}  // namespace ob
