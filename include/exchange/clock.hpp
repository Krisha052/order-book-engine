#pragma once

#include <chrono>
#include <cstdint>
#include <ctime>

namespace obx {

// Internal monotonic clock (ns). On Apple M1 it ticks every ~41.7 ns.
inline std::int64_t steady_ns() {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(
             std::chrono::steady_clock::now().time_since_epoch())
      .count();
}

// Published exchange time: UTC ns since the Unix epoch. Resolution is
// platform dependent (1 us on macOS, measured; ns on Linux).
inline std::uint64_t utc_ns() {
  timespec ts;
  clock_gettime(CLOCK_REALTIME, &ts);
  return static_cast<std::uint64_t>(ts.tv_sec) * 1'000'000'000ULL +
         static_cast<std::uint64_t>(ts.tv_nsec);
}

// Hint to the CPU that we are in a spin-wait loop.
inline void cpu_relax() {
#if defined(__aarch64__)
  asm volatile("yield" ::: "memory");
#elif defined(__x86_64__) || defined(__i386__)
  __builtin_ia32_pause();
#endif
}

}  // namespace obx
