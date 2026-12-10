// obexchange: the OBX test exchange.
//
//   ./bin/obexchange [--order-port 9001] [--md-port 9002] [--config FILE]
//                    [--truth-dir DIR] [--max-orders N] [--truth-capacity N]
//                    [--io-cpu N --engine-cpu N]   (Linux only)
//                    [--io-mode spin|poll|poll-cached]
//
// Prints one "OBX ready order_port=P md_port=Q" line once listening, runs
// until SIGINT/SIGTERM, then writes the truth log (if --truth-dir) and a
// summary line.

#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string>

#include "exchange/config.hpp"
#include "exchange/runtime.hpp"

namespace {

std::atomic<bool> g_stop{false};
void on_signal(int) { g_stop.store(true); }

[[noreturn]] void usage(const char* msg) {
  std::fprintf(stderr, "obexchange: %s\n", msg);
  std::fprintf(stderr,
               "usage: obexchange [--order-port P] [--md-port P] [--bind ADDR] [--config FILE]\n"
               "                  [--truth-dir DIR] [--max-orders N] [--truth-capacity N]\n"
               "                  [--io-cpu N] [--engine-cpu N] [--io-mode spin|poll|poll-cached]\n");
  std::exit(2);
}

unsigned long long num(const char* s) {
  char* end = nullptr;
  const unsigned long long v = std::strtoull(s, &end, 10);
  if (!end || *end) usage((std::string("not a number: ") + s).c_str());
  return v;
}

}  // namespace

int main(int argc, char** argv) {
  obx::RuntimeConfig cfg;
  std::string config_path;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto val = [&]() -> const char* {
      if (i + 1 >= argc) usage(("missing value for " + a).c_str());
      return argv[++i];
    };
    if (a == "--order-port") cfg.order_port = static_cast<std::uint16_t>(num(val()));
    else if (a == "--md-port") cfg.md_port = static_cast<std::uint16_t>(num(val()));
    else if (a == "--bind") cfg.bind_addr = val();
    else if (a == "--config") config_path = val();
    else if (a == "--truth-dir") cfg.truth_dir = val();
    else if (a == "--max-orders") cfg.core.max_orders = num(val());
    else if (a == "--truth-capacity") cfg.truth_capacity = num(val());
    else if (a == "--io-cpu") cfg.io_cpu = static_cast<int>(num(val()));
    else if (a == "--engine-cpu") cfg.engine_cpu = static_cast<int>(num(val()));
    else if (a == "--io-mode") {
      cfg.io_mode = val();
      if (cfg.io_mode != "poll" && cfg.io_mode != "poll-cached" && cfg.io_mode != "spin") {
        std::fprintf(stderr, "--io-mode must be poll, poll-cached or spin\n");
        return 2;
      }
    }
    else usage(("unknown option " + a).c_str());
  }

  if (!config_path.empty()) {
    obx::ConfigResult r = obx::load_config(config_path);
    for (const auto& e : obx::unimplemented_features(r.cfg)) r.errors.push_back(e);
    if (!r.ok()) {
      for (const auto& e : r.errors) std::fprintf(stderr, "obexchange: config: %s\n", e.c_str());
      return 2;
    }
    cfg.hidden = r.cfg;
  }

  std::signal(SIGINT, on_signal);
  std::signal(SIGTERM, on_signal);
  std::signal(SIGPIPE, SIG_IGN);

  try {
    obx::Exchange ex(cfg);
    ex.bind();
    std::printf("OBX ready order_port=%u md_port=%u\n", ex.order_port(), ex.md_port());
    std::fflush(stdout);
    ex.run(g_stop);
    ex.write_truth();
    std::printf("OBX stopped %s\n", ex.summary().c_str());
  } catch (const std::exception& e) {
    std::fprintf(stderr, "obexchange: %s\n", e.what());
    return 1;
  }
  return 0;
}
