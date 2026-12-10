#pragma once

// Bounded lock-free single-producer / single-consumer ring.
//
// One thread may call push(), one other thread may call pop(). The producer
// owns tail_, the consumer owns head_; each publishes its index with a
// release store and reads the other's with an acquire load, which orders the
// element copy before the index update that makes it visible. Indices are
// free-running 64-bit counters (no wraparound in practice), masked into a
// power-of-two buffer. head_ and tail_ sit on separate cache lines so the two
// threads don't false-share. Each side also caches the other's last-seen
// index so the common case touches only its own line.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <type_traits>

namespace obx {

template <class T>
class SpscRing {
  static_assert(std::is_trivially_copyable_v<T>, "ring elements are copied by value");

 public:
  explicit SpscRing(std::size_t capacity) : cap_(capacity), mask_(capacity - 1) {
    if (capacity < 2 || (capacity & (capacity - 1)) != 0)
      throw std::invalid_argument("SpscRing capacity must be a power of two >= 2");
    buf_ = std::make_unique<T[]>(capacity);
  }

  // Producer side.
  bool push(const T& v) {
    const std::uint64_t t = tail_.load(std::memory_order_relaxed);
    if (t - head_cache_ >= cap_) {
      head_cache_ = head_.load(std::memory_order_acquire);
      if (t - head_cache_ >= cap_) return false;
    }
    buf_[t & mask_] = v;
    tail_.store(t + 1, std::memory_order_release);
    return true;
  }
  // Free slots as seen by the producer (a lower bound).
  std::size_t free_space() {
    head_cache_ = head_.load(std::memory_order_acquire);
    return cap_ - static_cast<std::size_t>(tail_.load(std::memory_order_relaxed) - head_cache_);
  }

  // Consumer side.
  bool pop(T& out) {
    const std::uint64_t h = head_.load(std::memory_order_relaxed);
    if (h == tail_cache_) {
      tail_cache_ = tail_.load(std::memory_order_acquire);
      if (h == tail_cache_) return false;
    }
    out = buf_[h & mask_];
    head_.store(h + 1, std::memory_order_release);
    return true;
  }
  // Elements waiting, as seen by the consumer (a lower bound).
  std::size_t size_consumer() {
    tail_cache_ = tail_.load(std::memory_order_acquire);
    return static_cast<std::size_t>(tail_cache_ - head_.load(std::memory_order_relaxed));
  }

  std::size_t capacity() const { return cap_; }

 private:
  static constexpr std::size_t kLine = 64;
  const std::size_t cap_;
  const std::size_t mask_;
  std::unique_ptr<T[]> buf_;
  alignas(kLine) std::atomic<std::uint64_t> head_{0};  // written by consumer
  std::uint64_t tail_cache_ = 0;                       // consumer's copy of tail_
  alignas(kLine) std::atomic<std::uint64_t> tail_{0};  // written by producer
  std::uint64_t head_cache_ = 0;                       // producer's copy of head_
  alignas(kLine) char pad_[kLine] = {};
};

}  // namespace obx
