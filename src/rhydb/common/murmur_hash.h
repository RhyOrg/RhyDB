#pragma once

#include <cstdint>

namespace rhydb::common {

/// The 64-bit finalizer of MurmurHash3. A bijection on 64-bit values that maps 0 to 0.
/// Taken from https://lemire.me/blog/2018/08/15/fast-strongly-universal-64-bit-hashing-everywhere/
inline uint64_t murmur64(uint64_t value) {
   value ^= value >> 33;
   value *= 0xff51afd7ed558ccdULL;
   value ^= value >> 33;
   value *= 0xc4ceb9fe1a85ec53ULL;
   value ^= value >> 33;
   return value;
}

}  // namespace rhydb::common
