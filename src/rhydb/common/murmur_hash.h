#pragma once

#include <cstdint>

namespace rhydb::common {

/// The 64-bit finalizer of MurmurHash3, applied to `value` xor a fixed seed. A bijection on 64-bit
/// values. The seed keeps 0 from hashing to 0, which the plain finalizer does.
/// Taken from https://lemire.me/blog/2018/08/15/fast-strongly-universal-64-bit-hashing-everywhere/
inline uint64_t murmur64(uint64_t value) {
   value ^= 0x9E3779B97F4A7C15ULL;
   value ^= value >> 33;
   value *= 0xff51afd7ed558ccdULL;
   value ^= value >> 33;
   value *= 0xc4ceb9fe1a85ec53ULL;
   value ^= value >> 33;
   return value;
}

}  // namespace rhydb::common
