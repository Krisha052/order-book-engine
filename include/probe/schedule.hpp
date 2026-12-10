#pragma once

// Experiment schedules. A schedule is the complete list of messages the probe
// will send, with planned send times, generated from a seed before the run so
// that nothing random or data-dependent happens in the timing loop and the
// same seed always gives the same schedule.

#include <cstdint>
#include <random>
#include <string>
#include <vector>

namespace probe {

struct Action {
  std::int64_t planned_ns = 0;  // offset from the run's start time T0
  std::uint32_t trial = 0;
  std::uint16_t session = 0;  // index into the probe's sessions, 0..S-1
  char action = 'O';          // 'O' NewOrder, 'X' Cancel
  bool warmup = false;
  std::uint64_t client_order_id = 0;
  std::int64_t price = 0;
  std::uint32_t qty = 0;
  std::uint8_t side = 0;  // wire value: 1 buy, 2 sell
};

// E0 baseline: open-loop Poisson trials. Trial i starts at t_i (exponential
// gaps with mean mean_gap_us) with a 1-lot buy limit order from session
// i mod S at a uniformly random price in [price_lo, price_hi], and cancels it
// at t_i + cancel_offset_us. All orders are buys, so they never trade.
struct E0Params {
  std::uint64_t seed = 1;
  std::uint32_t trials = 20000;
  double mean_gap_us = 2000.0;
  double cancel_offset_us = 200.0;
  std::uint16_t sessions = 4;
  std::uint32_t warmup = 500;  // first trials marked warmup (kept, excluded from statistics)
  std::int64_t price_lo = 1000;
  std::int64_t price_hi = 1999;
};

// Empty string if the parameters are usable, otherwise what is wrong.
std::string validate(const E0Params& p);

// Sorted by planned time; ties keep trial order, order before cancel.
std::vector<Action> make_e0_schedule(const E0Params& p);

// Portable random draws. std::exponential_distribution and
// std::uniform_int_distribution are implementation-defined, so libc++ (macOS)
// and libstdc++ (Linux) would give different schedules from the same seed.
// mt19937_64 itself is fully specified by the standard.
double uniform01(std::mt19937_64& rng);  // [0, 1), 53 random bits
double exponential(std::mt19937_64& rng, double mean);
std::int64_t uniform_int(std::mt19937_64& rng, std::int64_t lo, std::int64_t hi);  // inclusive

}  // namespace probe
