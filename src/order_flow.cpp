#include "orderbook/order_flow.hpp"

#include <algorithm>
#include <cmath>
#include <fstream>
#include <random>
#include <sstream>
#include <stdexcept>

namespace ob {

namespace {

struct LiveOrder {
  OrderId id;
  Side side;
  Price price;
};

Price clamp_price(Price p, const FlowConfig& cfg) { return std::clamp(p, cfg.min_price, cfg.max_price); }

}  // namespace

std::vector<Event> generate_flow(const FlowConfig& cfg) {
  std::mt19937_64 rng(cfg.seed);
  std::uniform_real_distribution<double> uni(0.0, 1.0);
  std::geometric_distribution<int> passive_offset(0.15);  // ticks away from fair value
  std::uniform_int_distribution<int> cross_ticks(0, 4);   // ticks through the touch
  std::lognormal_distribution<double> size_dist(3.0, 0.8);  // median ~20 lots

  auto draw_qty = [&] {
    const double q = std::round(size_dist(rng));
    return static_cast<Qty>(std::clamp(q, 1.0, 5000.0));
  };
  auto draw_side = [&] { return uni(rng) < 0.5 ? Side::Buy : Side::Sell; };

  const Price margin = std::min<Price>(20, (cfg.max_price - cfg.min_price) / 4);
  // Latent fair value: a random walk that participants react to. Passive
  // orders quote around it; aggressive flow leans toward it. This is what
  // makes the book's prices move, levels empty and new best prices appear.
  Price fair = std::clamp(cfg.start_mid, cfg.min_price + margin, cfg.max_price - margin);

  // The generator runs its own copy of the book so that (a) new orders are
  // priced off the real best bid/ask, the way participants quote, and (b)
  // cancels and modifies can target orders that are actually still resting.
  OrderBookConfig shadow_cfg;
  shadow_cfg.min_price = cfg.min_price;
  shadow_cfg.max_price = cfg.max_price;
  shadow_cfg.expected_orders = std::max<std::size_t>(1024, cfg.target_resting * 2);
  OrderBook shadow(shadow_cfg);

  std::vector<Event> events;
  events.reserve(cfg.num_events);
  std::vector<LiveOrder> live;  // GTC orders we submitted (entries go stale once filled)
  OrderId next_id = 1;

  for (std::size_t i = 0; i < cfg.num_events; ++i) {
    if (uni(rng) < cfg.p_mid_move) {
      fair += uni(rng) < 0.5 ? -1 : 1;
      fair = std::clamp(fair, cfg.min_price + margin, cfg.max_price - margin);
    }
    const auto bb = shadow.best_bid();
    const auto ba = shadow.best_ask();
    const Price bid_ref = bb ? *bb : (ba ? *ba - 1 : fair);
    const Price ask_ref = ba ? *ba : (bb ? *bb + 1 : fair + 1);
    // Takers lean toward fair value: if it sits above the book mid, buys are
    // more likely to cross, and vice versa.
    const double gap_half_ticks = static_cast<double>(2 * fair + 1 - (bid_ref + ask_ref));
    const double p_aggr_buy = std::clamp(0.5 + cfg.taker_lean * gap_half_ticks, 0.05, 0.95);
    auto draw_taker_side = [&] { return uni(rng) < p_aggr_buy ? Side::Buy : Side::Sell; };

    Event e;
    const double r = uni(rng);
    bool touches_existing = r >= cfg.p_limit && r < cfg.p_limit + cfg.p_cancel + cfg.p_modify;

    std::size_t k = 0;
    if (touches_existing && cfg.realistic_cancels) {
      // Keep the book near a steady-state depth: while it is thinner than the
      // target, cancel/modify slots become new orders instead.
      if (shadow.order_count() < cfg.target_resting) touches_existing = false;
      while (touches_existing && !live.empty()) {
        k = rng() % live.size();
        if (shadow.contains(live[k].id)) break;
        live[k] = live.back();  // filled since we submitted it
        live.pop_back();
      }
    } else if (touches_existing && !live.empty()) {
      k = rng() % live.size();
    }

    if (touches_existing && !live.empty()) {
      e.id = live[k].id;
      e.side = live[k].side;
      if (r < cfg.p_limit + cfg.p_cancel) {
        e.type = EventType::Cancel;
        live[k] = live.back();
        live.pop_back();
      } else {
        e.type = EventType::Modify;
        e.qty = draw_qty();
        Price p = live[k].price;
        if (uni(rng) < 0.5) p += (uni(rng) < 0.5 ? -1 : 1) * (1 + static_cast<Price>(rng() % 3));
        e.price = clamp_price(p, cfg);
        live[k].price = e.price;
      }
    } else if (!touches_existing && r >= cfg.p_limit + cfg.p_cancel + cfg.p_modify) {
      e.type = EventType::Market;
      e.id = next_id++;
      e.side = draw_taker_side();
      e.qty = draw_qty();
    } else {
      e.type = EventType::Limit;
      e.id = next_id++;
      e.qty = draw_qty();
      const double t = uni(rng);
      e.tif = t < cfg.p_ioc ? TimeInForce::IOC
              : t < cfg.p_ioc + cfg.p_fok ? TimeInForce::FOK
                                           : TimeInForce::GTC;
      Price p;
      if (uni(rng) < cfg.p_aggressive) {  // take liquidity through the opposite touch
        e.side = draw_taker_side();
        p = e.side == Side::Buy ? ask_ref + cross_ticks(rng) : bid_ref - cross_ticks(rng);
      } else {  // quote around fair value without crossing the spread
        e.side = draw_side();
        p = e.side == Side::Buy ? std::min(fair - passive_offset(rng), ask_ref - 1)
                                : std::max(fair + 1 + passive_offset(rng), bid_ref + 1);
      }
      e.price = clamp_price(p, cfg);
      if (e.tif == TimeInForce::GTC) live.push_back({e.id, e.side, e.price});
    }

    apply(shadow, e);
    shadow.clear_trades();
    events.push_back(e);
  }
  return events;
}

ExecResult apply(OrderBook& book, const Event& e) {
  switch (e.type) {
    case EventType::Limit:
      return book.add_limit(e.id, e.side, e.price, e.qty, e.tif);
    case EventType::Market:
      return book.add_market(e.id, e.side, e.qty);
    case EventType::Cancel: {
      ExecResult r;
      if (!book.cancel(e.id)) r.reject = RejectReason::UnknownOrder;
      return r;
    }
    case EventType::Modify:
      return book.modify(e.id, e.price, e.qty);
  }
  return ExecResult{};
}

const char* to_string(EventType t) {
  switch (t) {
    case EventType::Limit: return "LIMIT";
    case EventType::Market: return "MARKET";
    case EventType::Cancel: return "CANCEL";
    case EventType::Modify: return "MODIFY";
  }
  return "?";
}

void write_events_csv(const std::string& path, const std::vector<Event>& events) {
  std::ofstream out(path);
  if (!out) throw std::runtime_error("cannot open " + path);
  out << "type,id,side,price,qty,tif\n";
  for (const Event& e : events) {
    out << to_string(e.type) << ',' << e.id << ',' << (e.side == Side::Buy ? 'B' : 'S') << ',' << e.price
        << ',' << e.qty << ',' << to_string(e.tif) << '\n';
  }
}

std::vector<Event> read_events_csv(const std::string& path) {
  std::ifstream in(path);
  if (!in) throw std::runtime_error("cannot open " + path);
  std::vector<Event> events;
  std::string line;
  std::size_t line_no = 0;
  while (std::getline(in, line)) {
    ++line_no;
    if (line.empty() || (line_no == 1 && line.rfind("type", 0) == 0)) continue;
    std::stringstream ss(line);
    std::string type, id, side, price, qty, tif;
    if (!std::getline(ss, type, ',') || !std::getline(ss, id, ',') || !std::getline(ss, side, ',') ||
        !std::getline(ss, price, ',') || !std::getline(ss, qty, ',') || !std::getline(ss, tif, ','))
      throw std::runtime_error("malformed line " + std::to_string(line_no) + ": " + line);
    if (!tif.empty() && tif.back() == '\r') tif.pop_back();

    Event e;
    if (type == "LIMIT") e.type = EventType::Limit;
    else if (type == "MARKET") e.type = EventType::Market;
    else if (type == "CANCEL") e.type = EventType::Cancel;
    else if (type == "MODIFY") e.type = EventType::Modify;
    else throw std::runtime_error("unknown event type on line " + std::to_string(line_no) + ": " + type);

    e.id = std::stoull(id);
    e.side = (side == "B" || side == "BUY") ? Side::Buy : Side::Sell;
    e.price = std::stoll(price);
    e.qty = static_cast<Qty>(std::stoul(qty));
    e.tif = tif == "IOC" ? TimeInForce::IOC : tif == "FOK" ? TimeInForce::FOK : TimeInForce::GTC;
    events.push_back(e);
  }
  return events;
}

}  // namespace ob
