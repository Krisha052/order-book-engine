#pragma once

// Open-addressing hash map with capacity reserved at construction.
//
// The gateway's order tables use this instead of std::unordered_map so that
// the engine thread does no allocation and no rehashing during a run: all
// slots are allocated up front, sized for `expected` entries at <= 50% load.
// If a run ever exceeds that, the map still grows (correctness first), but
// every growth is counted so the runtime can record it in the truth log and
// it can't silently distort a latency measurement.
//
// Linear probing with backward-shift deletion (no tombstones), the same
// scheme as ob::IdMap, generalized to any key with a hash function.

#include <cstddef>
#include <cstdint>
#include <vector>

namespace obx {

inline std::uint64_t mix64(std::uint64_t k) {  // murmur3 finalizer
  k ^= k >> 33;
  k *= 0xff51afd7ed558ccdULL;
  k ^= k >> 33;
  k *= 0xc4ceb9fe1a85ec53ULL;
  k ^= k >> 33;
  return k;
}

template <class K, class V, class Hash>
class FlatMap {
 public:
  explicit FlatMap(std::size_t expected = 1024) {
    std::size_t cap = 16;
    while (cap < expected * 2) cap <<= 1;
    slots_.assign(cap, Slot{});
    mask_ = cap - 1;
  }

  // Inserts or overwrites. Returns true if the key was new.
  bool insert_or_assign(const K& key, const V& value) {
    if (V* v = find(key)) {
      *v = value;
      return false;
    }
    if ((size_ + 1) * 2 > slots_.size()) grow();
    place(key, value);
    ++size_;
    return true;
  }

  V* find(const K& key) {
    std::size_t i = Hash{}(key) & mask_;
    while (slots_[i].used) {
      if (slots_[i].key == key) return &slots_[i].value;
      i = (i + 1) & mask_;
    }
    return nullptr;
  }
  const V* find(const K& key) const { return const_cast<FlatMap*>(this)->find(key); }

  bool erase(const K& key) {
    std::size_t i = Hash{}(key) & mask_;
    for (;;) {
      if (!slots_[i].used) return false;
      if (slots_[i].key == key) break;
      i = (i + 1) & mask_;
    }
    std::size_t j = i;
    for (;;) {
      j = (j + 1) & mask_;
      if (!slots_[j].used) break;
      const std::size_t home = Hash{}(slots_[j].key) & mask_;
      const bool home_in_range = (i <= j) ? (home > i && home <= j) : (home > i || home <= j);
      if (!home_in_range) {
        slots_[i] = slots_[j];
        i = j;
      }
    }
    slots_[i].used = false;
    --size_;
    return true;
  }

  std::size_t size() const { return size_; }
  std::size_t capacity() const { return slots_.size() / 2; }  // entries before growth
  std::size_t grow_count() const { return grows_; }

 private:
  struct Slot {
    K key{};
    V value{};
    bool used = false;
  };

  void place(const K& key, const V& value) {
    std::size_t i = Hash{}(key) & mask_;
    while (slots_[i].used) i = (i + 1) & mask_;
    slots_[i] = Slot{key, value, true};
  }

  void grow() {
    ++grows_;
    std::vector<Slot> old;
    old.swap(slots_);
    slots_.assign(old.size() * 2, Slot{});
    mask_ = slots_.size() - 1;
    for (const Slot& s : old)
      if (s.used) place(s.key, s.value);
  }

  std::vector<Slot> slots_;
  std::size_t mask_ = 0;
  std::size_t size_ = 0;
  std::size_t grows_ = 0;
};

}  // namespace obx
