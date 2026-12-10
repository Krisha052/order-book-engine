// Unit tests for the probe: schedule generation and log writing.

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include "harness.hpp"
#include "probe/records.hpp"
#include "probe/schedule.hpp"

using namespace probe;

namespace {

std::vector<std::string> read_lines(const std::string& path) {
  std::ifstream f(path);
  std::vector<std::string> out;
  for (std::string l; std::getline(f, l);) out.push_back(l);
  return out;
}
std::vector<std::string> split(const std::string& s) {
  std::vector<std::string> out;
  std::string cur;
  for (char c : s) {
    if (c == ',') {
      out.push_back(cur);
      cur.clear();
    } else {
      cur += c;
    }
  }
  out.push_back(cur);
  return out;
}
std::string tmp_path(const char* name) {
  return (std::filesystem::temp_directory_path() / (std::string("obptest_") + name)).string();
}

}  // namespace

TEST(random_draws_are_portable_and_in_range) {
  // mt19937_64's 10000th output is fixed by the C++ standard; checking it
  // guards the claim that schedules are identical on every platform.
  std::mt19937_64 g;
  g.discard(9999);
  CHECK_EQ(g(), 9981545732273789042ULL);
  std::mt19937_64 rng(5);
  for (int i = 0; i < 100000; ++i) {
    const double u = uniform01(rng);
    CHECK(u >= 0.0 && u < 1.0);
    const std::int64_t k = uniform_int(rng, 1000, 1999);
    CHECK(k >= 1000 && k <= 1999);
    CHECK(exponential(rng, 5.0) >= 0.0);
  }
}

TEST(schedule_is_deterministic) {
  E0Params p;
  p.trials = 2000;
  const auto a = make_e0_schedule(p);
  const auto b = make_e0_schedule(p);
  CHECK_EQ(a.size(), b.size());
  for (std::size_t i = 0; i < a.size(); ++i)
    CHECK(a[i].planned_ns == b[i].planned_ns && a[i].trial == b[i].trial && a[i].price == b[i].price &&
          a[i].action == b[i].action);
  p.seed = 2;
  const auto c = make_e0_schedule(p);
  CHECK(c[0].planned_ns != a[0].planned_ns || c[0].price != a[0].price);
}

TEST(schedule_structure) {
  E0Params p;
  p.trials = 5000;
  p.sessions = 4;
  p.warmup = 100;
  const auto s = make_e0_schedule(p);
  CHECK_EQ(s.size(), 10000u);
  std::map<std::uint32_t, std::int64_t> order_time;
  std::set<std::uint64_t> ids;
  std::int64_t last = -1;
  for (const Action& a : s) {
    CHECK(a.planned_ns >= last);  // sorted
    last = a.planned_ns;
    CHECK_EQ(a.session, a.trial % 4);
    CHECK(a.price >= p.price_lo && a.price <= p.price_hi);
    CHECK_EQ(a.side, 1);  // all buys: orders can never trade with each other
    CHECK_EQ(a.qty, 1u);
    CHECK_EQ(a.warmup, a.trial < 100);
    if (a.action == 'O') {
      order_time[a.trial] = a.planned_ns;
      CHECK(ids.insert(a.client_order_id).second);  // ids unique
    } else {
      CHECK_EQ(a.action, 'X');
      CHECK(order_time.count(a.trial) == 1);  // the cancel comes after its order
      CHECK_EQ(a.planned_ns - order_time[a.trial], 200'000);
    }
  }
}

TEST(schedule_gaps_are_exponential) {
  // With n = 20000 gaps of mean 2000 us, the sample mean has standard error
  // 2000 / sqrt(20000) = 14.1 us; allow 5 standard errors. For an exponential
  // distribution P(gap > mean) = e^-1 and the coefficient of variation is 1.
  E0Params p;
  const auto s = make_e0_schedule(p);
  std::vector<double> starts;
  for (const Action& a : s)
    if (a.action == 'O') starts.push_back(static_cast<double>(a.planned_ns) / 1000.0);
  CHECK_EQ(starts.size(), 20000u);
  double sum = 0, sumsq = 0;
  int above = 0;
  double prev = 0;
  for (double t : starts) {
    const double g = t - prev;
    prev = t;
    sum += g;
    sumsq += g * g;
    above += g > 2000.0;
  }
  const double n = static_cast<double>(starts.size());
  const double mean = sum / n;
  const double sd = std::sqrt(sumsq / n - mean * mean);
  CHECK(std::fabs(mean - 2000.0) < 5 * 2000.0 / std::sqrt(n));
  CHECK(std::fabs(sd / mean - 1.0) < 0.05);
  const double frac = above / n;
  const double se = std::sqrt(std::exp(-1.0) * (1 - std::exp(-1.0)) / n);
  CHECK(std::fabs(frac - std::exp(-1.0)) < 5 * se);
}

TEST(validate_rejects_bad_params) {
  E0Params p;
  CHECK(validate(p).empty());
  p.trials = 0;
  CHECK(!validate(p).empty());
  p = E0Params{};
  p.warmup = p.trials;
  CHECK(!validate(p).empty());
  p = E0Params{};
  p.price_hi = 70000;
  CHECK(!validate(p).empty());
  p = E0Params{};
  p.sessions = 0;
  CHECK(!validate(p).empty());
}

TEST(record_buffer_refuses_beyond_capacity) {
  RecordBuffer<int> b(3);
  CHECK(b.push(1) && b.push(2) && b.push(3));
  CHECK(!b.push(4));
  CHECK_EQ(b.rows().size(), 3u);
  CHECK_EQ(b.overflow(), 1u);
}

TEST(orders_csv_merges_in_time_order_with_fixed_columns) {
  E0Params p;
  p.trials = 1;
  p.sessions = 1;
  p.warmup = 0;
  const auto sched = make_e0_schedule(p);
  RunInfo info;
  info.run_id = "r";
  info.experiment = "baseline";
  info.session_ids = {101};

  std::vector<SendRec> sends(2);
  sends[0] = {1000, 1010, 1020, 1, sched[0].client_order_id, sched[0].price, 1, 0, 0, 'O'};
  sends[1] = {5000, 5010, 5020, 2, sched[1].client_order_id, 0, 0, 0, 0, 'X'};
  std::vector<RecvRec> recvs(2);
  recvs[0].t_recv = 3000;
  recvs[0].read_id = 1;
  recvs[0].msg = obx::Ack{1, 777, 1, sched[0].client_order_id, 9, sched[0].price, 1, 1, 1};
  recvs[1].t_recv = 7000;
  recvs[1].read_id = 2;
  recvs[1].msg = obx::CancelAck{2, 888, 2, sched[0].client_order_id, 9, 1, 1};

  const std::string path = tmp_path("orders.csv");
  CHECK(write_orders_csv(path, info, sched, sends, recvs));
  const auto lines = read_lines(path);
  CHECK_EQ(lines.size(), 5u);
  CHECK_EQ(lines[0], std::string(orders_csv_header()));
  const std::size_t ncol = split(lines[0]).size();
  CHECK_EQ(ncol, 23u);
  for (const auto& l : lines) CHECK_EQ(split(l).size(), ncol);

  std::map<std::string, std::size_t> col;
  const auto hdr = split(lines[0]);
  for (std::size_t i = 0; i < hdr.size(); ++i) col[hdr[i]] = i;
  const auto r1 = split(lines[1]), r2 = split(lines[2]), r3 = split(lines[3]), r4 = split(lines[4]);
  CHECK(r1[col["dir"]] == "send" && r1[col["msg_type"]] == "O" && r1[col["t_pre_ns"]] == "1010" &&
        r1[col["planned_ns"]] == "1000" && r1[col["trial"]] == "0" && r1[col["session_id"]] == "101");
  CHECK(r2[col["dir"]] == "recv" && r2[col["msg_type"]] == "A" && r2[col["exchange_ts_ns"]] == "777" &&
        r2[col["t_recv_ns"]] == "3000" && r2[col["trial"]] == "0" && r2[col["leaves_qty"]] == "1" &&
        r2[col["ack_type"]] == "1" && r2[col["t_pre_ns"]].empty());
  CHECK(r3[col["msg_type"]] == "X" && r3[col["price"]].empty());
  CHECK(r4[col["msg_type"]] == "C" && r4[col["qty"]] == "1" && r4[col["reason"]] == "1" &&
        r4[col["read_id"]] == "2");
  std::remove(path.c_str());
}

TEST(md_and_schedule_and_clock_csv) {
  std::vector<MdRec> md(2);
  md[0].t_recv = 5;
  md[0].read_id = 1;
  md[0].feed_seq = 10;
  md[0].msg = obx::MdBookUpdate{99, 1500, 3, 1};
  md[1].heartbeat = true;
  md[1].feed_seq = 11;
  const std::string mp = tmp_path("md.csv");
  CHECK(write_md_csv(mp, md));
  auto lines = read_lines(mp);
  CHECK_EQ(lines.size(), 3u);
  CHECK_EQ(lines[1], std::string("1,5,10,B,99,1500,3,1,"));
  CHECK_EQ(split(lines[2]).size(), split(lines[0]).size());

  E0Params p;
  p.trials = 3;
  p.warmup = 1;
  RunInfo info;
  info.session_ids = {101, 102, 103, 104};
  const std::string sp = tmp_path("schedule.csv");
  CHECK(write_schedule_csv(sp, info, make_e0_schedule(p)));
  lines = read_lines(sp);
  CHECK_EQ(lines.size(), 7u);
  CHECK(split(lines[1])[9] == "1");  // trial 0 is warmup

  const std::string cp = tmp_path("clock.csv");
  CHECK(write_clock_csv(cp, {{1, 2, 3}}));
  CHECK_EQ(read_lines(cp)[1], std::string("1,2,3"));
  std::remove(mp.c_str());
  std::remove(sp.c_str());
  std::remove(cp.c_str());
}

TEST(pairs_schedule_structure) {
  PairsParams p;
  p.seed = 9;
  p.pairs_per_delta = 30;
  p.deltas = 5;
  p.delta_lo_us = 10;
  p.delta_hi_us = 1000;
  p.warmup_pairs = 7;
  const auto grid = pair_deltas_ns(p);
  CHECK_EQ(grid.size(), 5u);
  CHECK_EQ(grid.front(), 10'000);
  CHECK_EQ(grid.back(), 1'000'000);
  CHECK_EQ(grid[2], 100'000);  // log spacing
  const auto s = make_pairs_schedule(p);
  const std::size_t pairs = 5 * 30 + 7;
  CHECK_EQ(s.size(), 4 * pairs);
  for (std::size_t i = 1; i < s.size(); ++i) CHECK(s[i - 1].planned_ns <= s[i].planned_ns);
  std::map<std::uint32_t, const Action*> order, cancel;
  for (const Action& a : s) (a.action == 'O' ? order : cancel)[a.trial] = &a;
  CHECK_EQ(order.size(), 2 * pairs);
  std::map<std::int64_t, int> per_delta;
  std::int64_t prev_end = 0;
  for (std::uint32_t k = 0; k < pairs; ++k) {
    const Action& a = *order[2 * k];
    const Action& b = *order[2 * k + 1];
    const std::int64_t d = b.planned_ns - a.planned_ns;
    CHECK(std::find(grid.begin(), grid.end(), d) != grid.end());
    CHECK(a.session != b.session);
    CHECK(a.warmup == (k < 7) && b.warmup == a.warmup);
    CHECK(a.planned_ns > prev_end);  // the next pair starts after the previous cancels
    CHECK_EQ(cancel[2 * k]->planned_ns, b.planned_ns + 200'000);
    CHECK_EQ(cancel[2 * k + 1]->planned_ns, b.planned_ns + 200'000);
    prev_end = b.planned_ns + 200'000;
    if (k >= 7) ++per_delta[d];
  }
  CHECK_EQ(per_delta.size(), 5u);
  for (const auto& [d, n] : per_delta) CHECK_EQ(n, 30);
  const auto again = make_pairs_schedule(p);
  CHECK(again.size() == s.size() && again.back().planned_ns == s.back().planned_ns);
}

TEST(pairs_validate) {
  PairsParams p;
  CHECK(validate(p).empty());
  p.sessions = 1;
  CHECK(!validate(p).empty());  // needs two sessions
  p = PairsParams{};
  p.delta_hi_us = 0.5;
  CHECK(!validate(p).empty());
}

int main(int argc, char** argv) { return harness::run_tests(argc, argv); }
