#pragma once

// ExchangeCore: everything the matching engine thread does to one inbound
// message, as a pure function of (state, message, exchange timestamp).
// No sockets, no threads, no clocks - timestamps are passed in - so every
// path can be unit tested deterministically.
//
// It wraps ob::OrderBook through its public API only, adding what an exchange
// needs on top: exchange order ids, per-session client order ids, fills for
// both counterparties with leaves quantities, and market-by-price data.

#include <cstddef>
#include <cstdint>
#include <vector>

#include "exchange/flat_map.hpp"
#include "orderbook/order_book.hpp"

namespace obx {

// Message from the I/O thread to the engine thread. Trivially copyable (it
// goes through an SpscRing); fields not used by a kind are zero.
struct InMsg {
  enum Kind : std::uint8_t {
    kNewOrder,
    kCancel,
    kModify,
    kLogout,         // participant logged out: cancel orders, then close
    kSessionClosed,  // connection already gone: cancel orders
  };
  std::uint8_t kind = kNewOrder;
  std::uint8_t side = 0;
  std::uint8_t ord_type = 0;
  std::uint8_t tif = 0;
  std::uint16_t slot = 0;  // connection slot in the I/O thread's table
  std::uint32_t session_id = 0;
  std::uint32_t qty = 0;  // qty, or new_qty for Modify
  std::uint64_t conn_id = 0;
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::int64_t price = 0;  // price, or new_price for Modify
  std::uint64_t msg_id = 0;  // gateway-assigned, joins the truth logs
  std::int64_t t_gw_in = 0;  // steady ns when the message came off the socket
};

// Message from the engine thread to the I/O thread: order-entry responses
// (addressed to a connection), market data, and control. Trivially copyable.
struct OutMsg {
  enum Kind : std::uint8_t {
    kAck,
    kReject,
    kFill,
    kCancelAck,
    kCloseConn,  // flush and close the connection (after Logout)
    kMdTrade,
    kMdBook,
    kMdEnd,  // end of one engine event's market data: send the packet
  };
  std::uint8_t kind = kAck;
  std::uint8_t side = 0;
  std::uint8_t liquidity = 0;
  std::uint8_t reason = 0;
  std::uint8_t ref_msg_type = 0;
  std::uint8_t ack_type = 0;
  std::uint16_t slot = 0;
  std::uint32_t qty = 0;         // fill qty, canceled qty, trade qty
  std::uint32_t leaves_qty = 0;  // Ack / Fill
  std::uint64_t conn_id = 0;
  std::uint64_t exchange_ts = 0;
  std::uint64_t client_seq = 0;
  std::uint64_t client_order_id = 0;
  std::uint64_t exchange_order_id = 0;
  std::uint64_t match_id = 0;
  std::int64_t price = 0;
  std::uint64_t level_qty = 0;  // MdBook
  std::uint64_t msg_id = 0;     // inbound message that caused this
};

struct CoreConfig {
  ob::Price min_price = 1;
  ob::Price max_price = 65535;
  std::uint32_t max_qty = 1'000'000;
  // Capacity reserved at startup for the order tables and the engine: the
  // number of orders *accepted over the whole run* (the client order id table
  // keeps every accepted id for the session's lifetime), not just live ones.
  // A run that accepts more still works, but the tables grow on the engine
  // thread; ExchangeCore::table_grows() reports it and the runtime logs it.
  std::size_t max_orders = 1'000'000;
  std::size_t max_conns = 64;
};

class ExchangeCore {
 public:
  explicit ExchangeCore(const CoreConfig& cfg = {});

  // Processes one message; appends responses and market data to `out`.
  void handle(const InMsg& m, std::uint64_t exchange_ts, std::vector<OutMsg>& out);

  const ob::OrderBook& book() const { return book_; }
  std::size_t live_orders() const { return by_eoid_.size(); }
  // Times any reserved table had to grow (should stay 0 in a sized run).
  std::size_t table_grows() const;

 private:
  static constexpr std::uint32_t kNil = UINT32_MAX;

  struct Order {
    std::uint64_t eoid = 0;
    std::uint64_t conn_id = 0;
    std::uint64_t client_order_id = 0;
    ob::Price price = 0;
    std::uint32_t remaining = 0;
    std::uint16_t slot = 0;
    std::uint8_t side = 0;
    std::uint32_t prev = kNil;  // per-connection list of live orders
    std::uint32_t next = kNil;
  };

  struct ClKey {
    std::uint64_t conn_id = 0;
    std::uint64_t client_order_id = 0;
    bool operator==(const ClKey&) const = default;
  };
  struct ClKeyHash {
    std::size_t operator()(const ClKey& k) const {
      return mix64(k.conn_id * 0x9e3779b97f4a7c15ULL ^ mix64(k.client_order_id));
    }
  };
  struct U64Hash {
    std::size_t operator()(std::uint64_t k) const { return mix64(k); }
  };

  void on_new_order(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out);
  void on_cancel(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out);
  void on_modify(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out);
  void on_session_end(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out);

  // Turns book_.trades() into Fills for both sides and MdTrades; updates
  // makers' remaining quantity. `taker_qty` is the taker's open quantity
  // before matching.
  void emit_trades(const InMsg& m, std::uint64_t ts, std::uint64_t taker_eoid,
                   std::uint8_t taker_side, std::uint32_t taker_qty, std::vector<OutMsg>& out);
  void emit_book_updates(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out);
  void touch(std::uint8_t side, ob::Price price);

  void reject(const InMsg& m, std::uint8_t reason, std::uint8_t ref_type, std::uint64_t ts,
              std::vector<OutMsg>& out);
  std::uint32_t add_order(const InMsg& m, std::uint64_t eoid, std::uint8_t side, ob::Price price,
                          std::uint32_t qty);
  void remove_order(std::uint32_t idx);
  Order* live_order(std::uint64_t conn_id, std::uint64_t client_order_id, std::uint32_t* idx);

  CoreConfig cfg_;
  ob::OrderBook book_;
  std::vector<Order> pool_;
  std::vector<std::uint32_t> free_;
  std::size_t pool_reserved_ = 0;
  std::size_t pool_grows_ = 0;
  FlatMap<std::uint64_t, std::uint32_t, U64Hash> by_eoid_;  // live: eoid -> pool index
  // Every accepted client order id of every session -> eoid (0 once the
  // order is no longer live). Enforces per-session uniqueness for the whole
  // session, and finds live orders for Cancel/Modify.
  FlatMap<ClKey, std::uint64_t, ClKeyHash> by_cl_;
  std::vector<std::uint32_t> conn_head_;  // per slot: first live order

  std::uint64_t next_eoid_ = 1;
  std::uint64_t next_match_ = 1;

  // Market data: last published quantity per price level, and the levels the
  // current event may have changed.
  std::vector<std::uint64_t> md_bid_;
  std::vector<std::uint64_t> md_ask_;
  std::vector<std::pair<std::uint8_t, ob::Price>> touched_;
  bool md_emitted_ = false;
};

}  // namespace obx
