#pragma once

// Threaded exchange runtime (DESIGN.md section 4): an I/O thread (sockets,
// framing, session checks, encoding, market data) and an engine thread
// (ExchangeCore), connected by two SPSC rings. Both threads spin.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

#include "exchange/config.hpp"
#include "exchange/core.hpp"

namespace obx {

struct RuntimeConfig {
  std::string bind_addr = "127.0.0.1";
  std::uint16_t order_port = 9001;  // 0 = pick a free port
  std::uint16_t md_port = 9002;     // 0 = pick a free port
  CoreConfig core;
  HiddenConfig hidden;
  std::string truth_dir;  // empty = don't write the truth log
  std::size_t truth_capacity = 1'000'000;  // records reserved per truth table
  std::size_t ring_capacity = 1 << 16;
  std::size_t write_buffer_limit = 4u << 20;  // per connection; exceeded = disconnect
  int io_cpu = -1;      // Linux only: pin the I/O thread to this CPU
  int engine_cpu = -1;  // Linux only: pin the engine thread to this CPU
  // I/O loop (see reports/baseline.md section 7):
  //   "spin"        no poll(): recv(MSG_DONTWAIT) on every open connection;
  //                 accept and subscriptions checked every 1024 iterations (default:
  //                 cut the mean loop pass from ~16 us to ~1.3 us on macOS)
  //   "poll"        rebuild the pollfd list and poll(0) every iteration (the original loop)
  //   "poll-cached" keep the pollfd list, rebuild only when connections change
  std::string io_mode = "spin";
};

class Exchange {
 public:
  explicit Exchange(const RuntimeConfig& cfg);
  ~Exchange();
  Exchange(const Exchange&) = delete;
  Exchange& operator=(const Exchange&) = delete;

  // Creates and binds the sockets. Throws std::runtime_error on failure.
  void bind();
  std::uint16_t order_port() const;
  std::uint16_t md_port() const;

  // Runs both threads until `stop` becomes true, then joins them.
  void run(const std::atomic<bool>& stop);

  // Writes the truth log CSVs and summary.txt into cfg.truth_dir.
  void write_truth() const;
  // One-line run summary (counts, drops, stalls, table growth).
  std::string summary() const;

 private:
  struct Impl;
  std::unique_ptr<Impl> impl_;
};

}  // namespace obx
