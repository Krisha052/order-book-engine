#include "exchange/config.hpp"

#include <charconv>
#include <fstream>
#include <map>
#include <sstream>

namespace obx {

namespace {

std::string trim(const std::string& s) {
  const auto b = s.find_first_not_of(" \t\r");
  if (b == std::string::npos) return "";
  const auto e = s.find_last_not_of(" \t\r");
  return s.substr(b, e - b + 1);
}

bool parse_bool(const std::string& v, bool& out) {
  if (v == "true") return out = true, true;
  if (v == "false") return out = false, true;
  return false;
}

bool parse_u64(const std::string& v, std::uint64_t& out) {
  const char* end = v.data() + v.size();
  auto [p, ec] = std::from_chars(v.data(), end, out);
  return ec == std::errc{} && p == end && !v.empty();
}

}  // namespace

ConfigResult parse_config(const std::string& text) {
  ConfigResult r;
  HiddenConfig& c = r.cfg;
  std::map<std::string, std::string> seen;
  std::istringstream in(text);
  std::string line;
  int lineno = 0;
  while (std::getline(in, line)) {
    ++lineno;
    const auto hash = line.find('#');
    if (hash != std::string::npos) line = line.substr(0, hash);
    line = trim(line);
    if (line.empty()) continue;
    const auto eq = line.find('=');
    const std::string where = "line " + std::to_string(lineno) + ": ";
    if (eq == std::string::npos) {
      r.errors.push_back(where + "expected key = value");
      continue;
    }
    const std::string key = trim(line.substr(0, eq));
    const std::string val = trim(line.substr(eq + 1));
    if (seen.count(key)) {
      r.errors.push_back(where + "duplicate key '" + key + "'");
      continue;
    }
    seen[key] = val;

    bool ok = true;
    if (key == "batch.enabled") ok = parse_bool(val, c.batch_enabled);
    else if (key == "batch.interval_us") ok = parse_u64(val, c.batch_interval_us) && c.batch_interval_us > 0;
    else if (key == "delay.enabled") ok = parse_bool(val, c.delay_enabled);
    else if (key == "delay.base_ns") ok = parse_u64(val, c.delay_base_ns);
    else if (key == "delay.slope_ns") ok = parse_u64(val, c.delay_slope_ns);
    else if (key == "throttle.enabled") ok = parse_bool(val, c.throttle_enabled);
    else if (key == "throttle.mode") ok = (c.throttle_mode = val, val == "reject" || val == "delay");
    else if (key == "throttle.limit") ok = parse_u64(val, c.throttle_limit) && c.throttle_limit > 0;
    else if (key == "throttle.window_us") ok = parse_u64(val, c.throttle_window_us) && c.throttle_window_us > 0;
    else if (key == "tiebreak.rule")
      ok = (c.tiebreak_rule = val, val == "arrival" || val == "random" || val == "session_asc" ||
                                       val == "session_desc");
    else if (key == "tiebreak.seed") ok = parse_u64(val, c.tiebreak_seed);
    else if (key == "publish.gateway_ts") ok = parse_bool(val, c.publish_gateway_ts);
    else {
      r.errors.push_back(where + "unknown key '" + key + "'");
      continue;
    }
    if (!ok) r.errors.push_back(where + "invalid value '" + val + "' for '" + key + "'");
  }

  if (c.tiebreak_rule != "arrival" && !c.batch_enabled)
    r.errors.push_back("tiebreak.rule = " + c.tiebreak_rule +
                       " requires batch.enabled = true (tie-breaking only applies within a batch)");
  if (c.publish_gateway_ts)
    r.errors.push_back("publish.gateway_ts is reserved for protocol version 2 and must be false");
  return r;
}

ConfigResult load_config(const std::string& path) {
  std::ifstream f(path);
  if (!f) {
    ConfigResult r;
    r.errors.push_back("cannot open config file '" + path + "'");
    return r;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  return parse_config(ss.str());
}

std::vector<std::string> unimplemented_features(const HiddenConfig& c) {
  std::vector<std::string> e;
  if (c.batch_enabled) e.push_back("batch.enabled: micro-batching is not implemented yet (milestone 4)");
  if (c.delay_enabled) e.push_back("delay.enabled: queuing delay is not implemented yet (milestone 5)");
  if (c.throttle_enabled) e.push_back("throttle.enabled: rate throttle is not implemented yet (milestone 5)");
  if (c.tiebreak_rule != "arrival") e.push_back("tiebreak.rule: tie-breaking is not implemented yet (milestone 5)");
  return e;
}

}  // namespace obx
