#include "exchange/core.hpp"

#include <algorithm>

#include "exchange/protocol.hpp"

namespace obx {

namespace {

ob::Side to_ob_side(std::uint8_t s) { return s == side::kBuy ? ob::Side::Buy : ob::Side::Sell; }
std::uint8_t from_ob_side(ob::Side s) { return s == ob::Side::Buy ? side::kBuy : side::kSell; }

ob::TimeInForce to_ob_tif(std::uint8_t t) {
  switch (t) {
    case tif::kIOC: return ob::TimeInForce::IOC;
    case tif::kFOK: return ob::TimeInForce::FOK;
    default: return ob::TimeInForce::GTC;
  }
}

std::uint8_t reject_reason_for(ob::RejectReason r) {
  switch (r) {
    case ob::RejectReason::InvalidQty: return reject_reason::kInvalidQty;
    case ob::RejectReason::InvalidPrice: return reject_reason::kInvalidPrice;
    case ob::RejectReason::UnknownOrder: return reject_reason::kUnknownOrder;
    case ob::RejectReason::FokUnfillable: return reject_reason::kFokUnfillable;
    // DuplicateId cannot happen: the gateway assigns engine ids itself.
    case ob::RejectReason::DuplicateId:
    case ob::RejectReason::None: break;
  }
  return reject_reason::kOther;
}

OutMsg base(const InMsg& m, OutMsg::Kind kind, std::uint64_t ts) {
  OutMsg o;
  o.kind = kind;
  o.slot = m.slot;
  o.conn_id = m.conn_id;
  o.exchange_ts = ts;
  o.msg_id = m.msg_id;
  return o;
}

}  // namespace

ExchangeCore::ExchangeCore(const CoreConfig& cfg)
    : cfg_(cfg),
      book_(ob::OrderBookConfig{cfg.min_price, cfg.max_price, cfg.max_orders}),
      by_eoid_(cfg.max_orders),
      by_cl_(cfg.max_orders),
      conn_head_(cfg.max_conns, kNil),
      md_bid_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1), 0),
      md_ask_(static_cast<std::size_t>(cfg.max_price - cfg.min_price + 1), 0) {
  pool_.reserve(cfg.max_orders);
  free_.reserve(cfg.max_orders);
  pool_reserved_ = cfg.max_orders;
  touched_.reserve(1024);
}

std::size_t ExchangeCore::table_grows() const {
  return by_eoid_.grow_count() + by_cl_.grow_count() + pool_grows_;
}

void ExchangeCore::handle(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out) {
  touched_.clear();
  md_emitted_ = false;
  switch (m.kind) {
    case InMsg::kNewOrder: on_new_order(m, ts, out); break;
    case InMsg::kCancel: on_cancel(m, ts, out); break;
    case InMsg::kModify: on_modify(m, ts, out); break;
    case InMsg::kLogout:
    case InMsg::kSessionClosed: on_session_end(m, ts, out); break;
  }
  emit_book_updates(m, ts, out);
  if (md_emitted_) out.push_back(base(m, OutMsg::kMdEnd, ts));
  if (m.kind == InMsg::kLogout) out.push_back(base(m, OutMsg::kCloseConn, ts));
  book_.clear_trades();
}

// ------------------------------------------------------------------ handlers

void ExchangeCore::on_new_order(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out) {
  if (m.qty == 0 || m.qty > cfg_.max_qty) return reject(m, reject_reason::kInvalidQty, kNewOrder, ts, out);
  if (by_cl_.find(ClKey{m.conn_id, m.client_order_id}))
    return reject(m, reject_reason::kDuplicateClientOrderId, kNewOrder, ts, out);

  const std::uint64_t eoid = next_eoid_;
  const bool market = m.ord_type == ord_type::kMarket;
  const ob::ExecResult res = market
                                 ? book_.add_market(eoid, to_ob_side(m.side), m.qty)
                                 : book_.add_limit(eoid, to_ob_side(m.side), m.price, m.qty, to_ob_tif(m.tif));
  if (!res.ok()) return reject(m, reject_reason_for(res.reject), kNewOrder, ts, out);
  ++next_eoid_;

  OutMsg ack = base(m, OutMsg::kAck, ts);
  ack.client_seq = m.client_seq;
  ack.client_order_id = m.client_order_id;
  ack.exchange_order_id = eoid;
  ack.price = market ? 0 : m.price;
  ack.leaves_qty = res.resting;
  ack.ack_type = ack_type::kNew;
  ack.side = m.side;
  out.push_back(ack);

  emit_trades(m, ts, eoid, m.side, m.qty, out);
  if (res.resting > 0) {
    add_order(m, eoid, m.side, m.price, res.resting);
    by_cl_.insert_or_assign(ClKey{m.conn_id, m.client_order_id}, eoid);
    touch(m.side, m.price);
  } else {
    by_cl_.insert_or_assign(ClKey{m.conn_id, m.client_order_id}, 0);
  }
}

void ExchangeCore::on_cancel(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out) {
  std::uint32_t idx = kNil;
  Order* o = live_order(m.conn_id, m.client_order_id, &idx);
  if (!o) return reject(m, reject_reason::kUnknownOrder, kCancel, ts, out);
  book_.cancel(o->eoid);

  OutMsg ca = base(m, OutMsg::kCancelAck, ts);
  ca.client_seq = m.client_seq;
  ca.client_order_id = m.client_order_id;
  ca.exchange_order_id = o->eoid;
  ca.qty = o->remaining;
  ca.reason = 1;
  out.push_back(ca);

  touch(o->side, o->price);
  remove_order(idx);
}

void ExchangeCore::on_modify(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out) {
  std::uint32_t idx = kNil;
  Order* o = live_order(m.conn_id, m.client_order_id, &idx);
  if (!o) return reject(m, reject_reason::kUnknownOrder, kModify, ts, out);
  if (m.qty > cfg_.max_qty) return reject(m, reject_reason::kInvalidQty, kModify, ts, out);

  if (m.qty == 0) {  // modify to zero = cancel
    on_cancel(m, ts, out);
    return;
  }

  const std::uint64_t eoid = o->eoid;
  const std::uint8_t side = o->side;
  const ob::Price old_price = o->price;
  const ob::ExecResult res = book_.modify(eoid, m.price, m.qty);
  if (!res.ok()) return reject(m, reject_reason_for(res.reject), kModify, ts, out);

  OutMsg ack = base(m, OutMsg::kAck, ts);
  ack.client_seq = m.client_seq;
  ack.client_order_id = m.client_order_id;
  ack.exchange_order_id = eoid;
  ack.price = m.price;
  ack.leaves_qty = res.resting;
  ack.ack_type = ack_type::kModify;
  ack.side = side;
  out.push_back(ack);

  emit_trades(m, ts, eoid, side, m.qty, out);
  touch(side, old_price);
  touch(side, m.price);
  // emit_trades never touches the modified order itself (it is the taker),
  // so `o` is still valid here.
  if (res.resting > 0) {
    o->price = m.price;
    o->remaining = res.resting;
  } else {
    remove_order(idx);
  }
}

void ExchangeCore::on_session_end(const InMsg& m, std::uint64_t, std::vector<OutMsg>&) {
  if (m.slot >= conn_head_.size()) return;
  std::uint32_t idx = conn_head_[m.slot];
  while (idx != kNil) {
    Order& o = pool_[idx];
    const std::uint32_t next = o.next;
    if (o.conn_id == m.conn_id) {
      book_.cancel(o.eoid);
      touch(o.side, o.price);
      remove_order(idx);
    }
    idx = next;
  }
}

// ------------------------------------------------------------------ helpers

void ExchangeCore::emit_trades(const InMsg& m, std::uint64_t ts, std::uint64_t taker_eoid,
                               std::uint8_t taker_side, std::uint32_t taker_qty,
                               std::vector<OutMsg>& out) {
  std::uint32_t taker_open = taker_qty;
  for (const ob::Trade& t : book_.trades()) {
    const std::uint64_t match_id = next_match_++;
    taker_open -= t.qty;

    OutMsg tf = base(m, OutMsg::kFill, ts);
    tf.client_order_id = m.client_order_id;
    tf.exchange_order_id = taker_eoid;
    tf.match_id = match_id;
    tf.price = t.price;
    tf.qty = t.qty;
    tf.leaves_qty = taker_open;
    tf.side = taker_side;
    tf.liquidity = liquidity::kRemoved;
    out.push_back(tf);

    const std::uint32_t* mi = by_eoid_.find(t.maker);
    if (mi) {
      const std::uint32_t idx = *mi;
      Order& mk = pool_[idx];
      mk.remaining -= t.qty;
      OutMsg mf = base(m, OutMsg::kFill, ts);
      mf.slot = mk.slot;
      mf.conn_id = mk.conn_id;
      mf.client_order_id = mk.client_order_id;
      mf.exchange_order_id = mk.eoid;
      mf.match_id = match_id;
      mf.price = t.price;
      mf.qty = t.qty;
      mf.leaves_qty = mk.remaining;
      mf.side = mk.side;
      mf.liquidity = liquidity::kAdded;
      out.push_back(mf);
      touch(mk.side, mk.price);
      if (mk.remaining == 0) remove_order(idx);
    }

    OutMsg md = base(m, OutMsg::kMdTrade, ts);
    md.match_id = match_id;
    md.price = t.price;
    md.qty = t.qty;
    md.side = from_ob_side(t.taker_side);
    out.push_back(md);
    md_emitted_ = true;
  }
}

void ExchangeCore::touch(std::uint8_t side, ob::Price price) {
  if (price < cfg_.min_price || price > cfg_.max_price) return;
  touched_.emplace_back(side, price);
}

void ExchangeCore::emit_book_updates(const InMsg& m, std::uint64_t ts, std::vector<OutMsg>& out) {
  for (const auto& [side, price] : touched_) {
    std::vector<std::uint64_t>& cache = side == side::kBuy ? md_bid_ : md_ask_;
    const std::size_t i = static_cast<std::size_t>(price - cfg_.min_price);
    const std::uint64_t q = book_.volume_at(to_ob_side(side), price);
    if (q == cache[i]) continue;  // unchanged, or already published this event
    cache[i] = q;
    OutMsg b = base(m, OutMsg::kMdBook, ts);
    b.side = side;
    b.price = price;
    b.level_qty = q;
    out.push_back(b);
    md_emitted_ = true;
  }
}

void ExchangeCore::reject(const InMsg& m, std::uint8_t reason, std::uint8_t ref_type, std::uint64_t ts,
                          std::vector<OutMsg>& out) {
  OutMsg r = base(m, OutMsg::kReject, ts);
  r.client_seq = m.client_seq;
  r.client_order_id = m.client_order_id;
  r.reason = reason;
  r.ref_msg_type = ref_type;
  out.push_back(r);
}

std::uint32_t ExchangeCore::add_order(const InMsg& m, std::uint64_t eoid, std::uint8_t side,
                                      ob::Price price, std::uint32_t qty) {
  std::uint32_t idx;
  if (!free_.empty()) {
    idx = free_.back();
    free_.pop_back();
  } else {
    if (pool_.size() == pool_reserved_) {
      ++pool_grows_;
      pool_reserved_ *= 2;
      pool_.reserve(pool_reserved_);
    }
    idx = static_cast<std::uint32_t>(pool_.size());
    pool_.emplace_back();
  }
  Order& o = pool_[idx];
  o = Order{eoid, m.conn_id, m.client_order_id, price, qty, m.slot, side, kNil, kNil};
  if (m.slot < conn_head_.size()) {
    o.next = conn_head_[m.slot];
    if (o.next != kNil) pool_[o.next].prev = idx;
    conn_head_[m.slot] = idx;
  }
  by_eoid_.insert_or_assign(eoid, idx);
  return idx;
}

void ExchangeCore::remove_order(std::uint32_t idx) {
  Order& o = pool_[idx];
  if (o.prev != kNil) {
    pool_[o.prev].next = o.next;
  } else if (o.slot < conn_head_.size()) {
    conn_head_[o.slot] = o.next;
  }
  if (o.next != kNil) pool_[o.next].prev = o.prev;
  by_eoid_.erase(o.eoid);
  if (std::uint64_t* v = by_cl_.find(ClKey{o.conn_id, o.client_order_id})) *v = 0;
  o = Order{};
  free_.push_back(idx);
}

ExchangeCore::Order* ExchangeCore::live_order(std::uint64_t conn_id, std::uint64_t client_order_id,
                                              std::uint32_t* idx) {
  const std::uint64_t* eoid = by_cl_.find(ClKey{conn_id, client_order_id});
  if (!eoid || *eoid == 0) return nullptr;
  const std::uint32_t* i = by_eoid_.find(*eoid);
  if (!i) return nullptr;
  *idx = *i;
  return &pool_[*i];
}

}  // namespace obx
