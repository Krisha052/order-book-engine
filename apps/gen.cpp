// Write a synthetic order-flow file for replay.
//
//   bin/obgen <out.csv> [--events N] [--seed S]

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "orderbook/order_flow.hpp"

int main(int argc, char** argv) {
  if (argc < 2) {
    std::fprintf(stderr, "usage: %s <out.csv> [--events N] [--seed S]\n", argv[0]);
    return 2;
  }
  ob::FlowConfig cfg;
  const std::string out = argv[1];
  for (int i = 2; i + 1 < argc; i += 2) {
    if (!std::strcmp(argv[i], "--events")) cfg.num_events = std::strtoull(argv[i + 1], nullptr, 10);
    else if (!std::strcmp(argv[i], "--seed")) cfg.seed = std::strtoull(argv[i + 1], nullptr, 10);
    else {
      std::fprintf(stderr, "unknown flag %s\n", argv[i]);
      return 2;
    }
  }
  const auto events = ob::generate_flow(cfg);
  ob::write_events_csv(out, events);
  std::printf("Wrote %zu events to %s\n", events.size(), out.c_str());
  return 0;
}
