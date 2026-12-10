#include "probe/schedule.hpp"

#include <algorithm>
#include <cmath>

namespace probe {

double uniform01(std::mt19937_64& rng) { return static_cast<double>(rng() >> 11) * 0x1.0p-53; }

double exponential(std::mt19937_64& rng, double mean) {
  // Inverse CDF; 1 - u is in (0, 1], so log never sees 0.
  return -mean * std::log(1.0 - uniform01(rng));
}

std::int64_t uniform_int(std::mt19937_64& rng, std::int64_t lo, std::int64_t hi) {
  // Rejection sampling: exact uniformity, no modulo bias.
  const std::uint64_t span = static_cast<std::uint64_t>(hi - lo) + 1;
  const std::uint64_t limit = UINT64_MAX - UINT64_MAX % span;
  std::uint64_t x;
  do x = rng();
  while (x >= limit);
  return lo + static_cast<std::int64_t>(x % span);
}

std::string validate(const E0Params& p) {
  if (p.trials == 0) return "trials must be > 0";
  if (p.sessions == 0 || p.sessions > 64) return "sessions must be 1..64";
  if (!(p.mean_gap_us > 0)) return "mean_gap_us must be > 0";
  if (!(p.cancel_offset_us > 0)) return "cancel_offset_us must be > 0";
  if (p.warmup >= p.trials) return "warmup must be < trials";
  if (p.price_lo < 1 || p.price_hi > 65535 || p.price_lo > p.price_hi) return "price band must lie in 1..65535";
  return {};
}

std::vector<Action> make_e0_schedule(const E0Params& p) {
  std::mt19937_64 rng(p.seed);
  std::vector<Action> out;
  out.reserve(2 * static_cast<std::size_t>(p.trials));
  double t_us = 0;
  const auto cancel_ns = static_cast<std::int64_t>(std::llround(p.cancel_offset_us * 1000.0));
  for (std::uint32_t i = 0; i < p.trials; ++i) {
    t_us += exponential(rng, p.mean_gap_us);
    Action o;
    o.planned_ns = static_cast<std::int64_t>(std::llround(t_us * 1000.0));
    o.trial = i;
    o.session = static_cast<std::uint16_t>(i % p.sessions);
    o.action = 'O';
    o.warmup = i < p.warmup;
    o.client_order_id = static_cast<std::uint64_t>(i) + 1;  // unique for the whole run
    o.price = uniform_int(rng, p.price_lo, p.price_hi);
    o.qty = 1;
    o.side = 1;
    Action x = o;
    x.action = 'X';
    x.planned_ns = o.planned_ns + cancel_ns;
    out.push_back(o);
    out.push_back(x);
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const Action& a, const Action& b) { return a.planned_ns < b.planned_ns; });
  return out;
}

}  // namespace probe
