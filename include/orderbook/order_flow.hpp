#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "orderbook/order_book.hpp"
#include "orderbook/types.hpp"

namespace ob {

enum class EventType : std::uint8_t { Limit, Market, Cancel, Modify };

// One order-entry message. Fields that do not apply to a type are ignored
// (e.g. price for Market, everything but id for Cancel).
struct Event {
  EventType type = EventType::Limit;
  Side side = Side::Buy;
  TimeInForce tif = TimeInForce::GTC;
  OrderId id = 0;
  Price price = 0;
  Qty qty = 0;

  bool operator==(const Event&) const = default;
};

// Parameters for the synthetic order-flow generator. A latent fair value
// random-walks; passive orders quote around it without crossing, takers lean
// toward it, and cancels target live orders. Defaults approximate a liquid
// single instrument: activity concentrates near the touch, cancels are a
// large share of messages, and prices drift so levels empty and refill.
struct FlowConfig {
  std::uint64_t seed = 42;
  std::size_t num_events = 1'000'000;
  Price min_price = 0;
  Price max_price = 65535;
  Price start_mid = 32768;

  double p_limit = 0.50;   // new limit orders
  double p_cancel = 0.40;  // cancels of resting orders
  double p_modify = 0.05;  // modifies; remainder are market orders
  double p_aggressive = 0.10;  // share of limit orders priced through the opposite touch
  double taker_lean = 0.08;    // per half-tick gap between fair value and book mid
  double p_ioc = 0.07;
  double p_fok = 0.03;
  double p_mid_move = 0.05;  // chance per event that fair value moves one tick

  // true: cancels/modifies target orders that are still resting (tracked with
  // a shadow book), like real participants. false: target any previously
  // submitted order, so many cancels miss (useful for testing reject paths).
  bool realistic_cancels = true;
  // With realistic cancels, the generator holds the book near this many
  // resting orders (cancel slots become new orders while it is thinner).
  std::size_t target_resting = 1000;
};

std::vector<Event> generate_flow(const FlowConfig& cfg);

// Apply one event to a book. Cancels that miss (order already filled or
// cancelled) are reported as RejectReason::UnknownOrder.
ExecResult apply(OrderBook& book, const Event& e);

const char* to_string(EventType t);

// CSV with header: type,id,side,price,qty,tif
void write_events_csv(const std::string& path, const std::vector<Event>& events);
std::vector<Event> read_events_csv(const std::string& path);

}  // namespace ob
