#pragma once

// Little-endian load/store helpers for the wire protocol.
//
// Fields are copied with memcpy rather than by casting a packed struct onto
// the buffer: a cast would be an unaligned access and a strict-aliasing
// violation (both undefined behavior), and would bake in the host byte order.
// On a little-endian host these compile to a single load or store.

#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace obx {

template <std::integral T>
inline void store_le(std::uint8_t* p, T v) {
  if constexpr (std::endian::native == std::endian::little) {
    std::memcpy(p, &v, sizeof(T));
  } else {
    using U = std::make_unsigned_t<T>;
    U u = static_cast<U>(v);
    for (std::size_t i = 0; i < sizeof(T); ++i) p[i] = static_cast<std::uint8_t>(u >> (8 * i));
  }
}

template <std::integral T>
inline T load_le(const std::uint8_t* p) {
  if constexpr (std::endian::native == std::endian::little) {
    T v;
    std::memcpy(&v, p, sizeof(T));
    return v;
  } else {
    using U = std::make_unsigned_t<T>;
    U u = 0;
    for (std::size_t i = 0; i < sizeof(T); ++i) u |= static_cast<U>(p[i]) << (8 * i);
    return static_cast<T>(u);
  }
}

}  // namespace obx
