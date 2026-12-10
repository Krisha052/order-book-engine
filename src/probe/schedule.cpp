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

std::string validate(const PairsParams& p) {
  if (p.pairs_per_delta == 0 || p.deltas == 0) return "pairs_per_delta and deltas must be > 0";
  if (p.sessions < 2 || p.sessions > 64) return "pairs need 2..64 sessions";
  if (!(p.delta_lo_us > 0) || !(p.delta_hi_us >= p.delta_lo_us)) return "need 0 < delta_lo_us <= delta_hi_us";
  if (p.deltas > 1 && !(p.delta_hi_us > p.delta_lo_us)) return "several deltas need delta_hi_us > delta_lo_us";
  if (!(p.pair_gap_us > 0) || !(p.cancel_offset_us > 0)) return "pair_gap_us and cancel_offset_us must be > 0";
  if (p.price_lo < 1 || p.price_hi > 65535 || p.price_lo > p.price_hi) return "price band must lie in 1..65535";
  return {};
}

std::vector<std::int64_t> pair_deltas_ns(const PairsParams& p) {
  std::vector<std::int64_t> d;
  for (std::uint32_t i = 0; i < p.deltas; ++i) {
    const double f = p.deltas == 1 ? 0.0 : static_cast<double>(i) / (p.deltas - 1);
    d.push_back(std::llround(1000.0 * p.delta_lo_us * std::pow(p.delta_hi_us / p.delta_lo_us, f)));
  }
  return d;
}

std::vector<Action> make_pairs_schedule(const PairsParams& p) {
  std::mt19937_64 rng(p.seed);
  const std::vector<std::int64_t> grid = pair_deltas_ns(p);
  // Measured pairs: every delta pairs_per_delta times, shuffled (Fisher-Yates
  // with the portable uniform_int, so both platforms agree).
  std::vector<std::int64_t> deltas;
  for (std::int64_t d : grid)
    for (std::uint32_t k = 0; k < p.pairs_per_delta; ++k) deltas.push_back(d);
  for (std::size_t i = deltas.size(); i > 1; --i)
    std::swap(deltas[i - 1], deltas[static_cast<std::size_t>(uniform_int(rng, 0, static_cast<std::int64_t>(i) - 1))]);
  std::vector<std::int64_t> warm;
  for (std::uint32_t k = 0; k < p.warmup_pairs; ++k)
    warm.push_back(grid[static_cast<std::size_t>(uniform_int(rng, 0, static_cast<std::int64_t>(grid.size()) - 1))]);
  deltas.insert(deltas.begin(), warm.begin(), warm.end());

  std::vector<Action> out;
  out.reserve(4 * deltas.size());
  const auto cancel_ns = static_cast<std::int64_t>(std::llround(p.cancel_offset_us * 1000.0));
  double t_us = 0;  // end of the previous pair (its cancels)
  for (std::size_t k = 0; k < deltas.size(); ++k) {
    t_us += exponential(rng, p.pair_gap_us);
    const std::int64_t t_a = std::llround(t_us * 1000.0);
    const std::int64_t t_b = t_a + deltas[k];
    for (int leg = 0; leg < 2; ++leg) {
      Action o;
      o.trial = static_cast<std::uint32_t>(2 * k + leg);
      o.planned_ns = leg == 0 ? t_a : t_b;
      o.session = static_cast<std::uint16_t>((k + leg) % p.sessions);
      o.action = 'O';
      o.warmup = k < p.warmup_pairs;
      o.client_order_id = o.trial + 1;
      o.price = uniform_int(rng, p.price_lo, p.price_hi);
      o.qty = 1;
      o.side = 1;
      Action x = o;
      x.action = 'X';
      x.planned_ns = t_b + cancel_ns;
      out.push_back(o);
      out.push_back(x);
    }
    t_us = static_cast<double>(t_b + cancel_ns) / 1000.0;
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const Action& a, const Action& b) { return a.planned_ns < b.planned_ns; });
  return out;
}

}  // namespace probe
