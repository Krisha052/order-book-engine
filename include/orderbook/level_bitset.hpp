#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace ob {

// Two-level bitset over price-level indices. Bit i is set when level i has at
// least one resting order. A summary word tracks which 64-bit words are
// non-zero, so finding the next non-empty level is a couple of count-zero
// instructions instead of a linear scan over empty levels.
class LevelBitset {
 public:
  static constexpr std::size_t npos = static_cast<std::size_t>(-1);

  explicit LevelBitset(std::size_t n)
      : n_(n), words_((n + 63) / 64, 0), summary_((words_.size() + 63) / 64, 0) {}

  std::size_t size() const { return n_; }

  bool test(std::size_t i) const { return (words_[i >> 6] >> (i & 63)) & 1ULL; }

  void set(std::size_t i) {
    const std::size_t w = i >> 6;
    if (words_[w] == 0) summary_[w >> 6] |= 1ULL << (w & 63);
    words_[w] |= 1ULL << (i & 63);
  }

  void clear(std::size_t i) {
    const std::size_t w = i >> 6;
    words_[w] &= ~(1ULL << (i & 63));
    if (words_[w] == 0) summary_[w >> 6] &= ~(1ULL << (w & 63));
  }

  // Lowest set index >= i, or npos.
  std::size_t find_next(std::size_t i) const {
    if (i >= n_) return npos;
    const std::size_t w = i >> 6;
    const std::uint64_t m = words_[w] & (~0ULL << (i & 63));
    if (m) return (w << 6) + ctz(m);

    const std::size_t wn = w + 1;
    std::size_t s = wn >> 6;
    if (s >= summary_.size()) return npos;
    std::uint64_t sm = summary_[s] & (~0ULL << (wn & 63));
    for (;;) {
      if (sm) {
        const std::size_t ww = (s << 6) + ctz(sm);
        return (ww << 6) + ctz(words_[ww]);
      }
      if (++s >= summary_.size()) return npos;
      sm = summary_[s];
    }
  }

  // Highest set index <= i, or npos.
  std::size_t find_prev(std::size_t i) const {
    if (i >= n_) i = n_ - 1;
    const std::size_t w = i >> 6;
    const std::uint64_t m = words_[w] & mask_upto(i & 63);
    if (m) return (w << 6) + 63 - clz(m);
    if (w == 0) return npos;

    const std::size_t wp = w - 1;
    std::size_t s = wp >> 6;
    std::uint64_t sm = summary_[s] & mask_upto(wp & 63);
    for (;;) {
      if (sm) {
        const std::size_t ww = (s << 6) + 63 - clz(sm);
        return (ww << 6) + 63 - clz(words_[ww]);
      }
      if (s == 0) return npos;
      sm = summary_[--s];
    }
  }

 private:
  static std::uint64_t mask_upto(std::size_t b) {  // bits 0..b inclusive
    return b == 63 ? ~0ULL : ((1ULL << (b + 1)) - 1);
  }
  static std::size_t ctz(std::uint64_t x) { return static_cast<std::size_t>(__builtin_ctzll(x)); }
  static std::size_t clz(std::uint64_t x) { return static_cast<std::size_t>(__builtin_clzll(x)); }

  std::size_t n_;
  std::vector<std::uint64_t> words_;
  std::vector<std::uint64_t> summary_;
};

}  // namespace ob
