#pragma once

// Hidden-behavior configuration (DESIGN.md section 7): a flat key = value
// file with # comments. Unknown keys and invalid combinations are errors, so a
// typo can never silently switch a behavior off.

#include <cstdint>
#include <string>
#include <vector>

namespace obx {

struct HiddenConfig {
  bool batch_enabled = false;
  std::uint64_t batch_interval_us = 500;

  bool delay_enabled = false;
  std::uint64_t delay_base_ns = 0;
  std::uint64_t delay_slope_ns = 0;

  bool throttle_enabled = false;
  std::string throttle_mode = "reject";  // reject | delay
  std::uint64_t throttle_limit = 20;
  std::uint64_t throttle_window_us = 10'000;

  std::string tiebreak_rule = "arrival";  // arrival | random | session_asc | session_desc
  std::uint64_t tiebreak_seed = 0;

  bool publish_gateway_ts = false;  // reserved for protocol v2
};

struct ConfigResult {
  HiddenConfig cfg;
  std::vector<std::string> errors;
  bool ok() const { return errors.empty(); }
};

ConfigResult parse_config(const std::string& text);
ConfigResult load_config(const std::string& path);

// Errors for behaviors that are configured but not built yet. Kept separate
// from parsing so the parser can be tested against the full key set.
std::vector<std::string> unimplemented_features(const HiddenConfig& cfg);

}  // namespace obx
