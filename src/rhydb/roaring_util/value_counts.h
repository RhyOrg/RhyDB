#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

#include "rhydb/common/cpu_features.h"
#include "rhydb/roaring_util/roaring_container.h"

namespace rhydb::roaring_util {

/// Number of values in the range of a container, i.e. rows of a chunk.
inline constexpr size_t CONTAINER_VALUES = BITSET_CONTAINER_WORDS * 64;

/// Whether `ValueCounts::select` returns the values whose count is equal to or at least the given
/// count.
enum class CountComparison : uint8_t {
   EQUAL,
   AT_LEAST,
};

/// A counter for each value of a container's range, i.e. for each row of a chunk, to which the
/// values of containers are added or from which they are subtracted. Adding a container costs as
/// much as the values of an array or run container, and one pass over the words of a bitset
/// container, which uses AVX-512 where the CPU has it.
///
/// `Count` is `uint16_t` or `uint32_t`. Counts wrap around like their type, so callers must keep
/// them in its range.
template <typename Count>
class ValueCounts {
   std::vector<Count> counts;

  public:
   /// Starts every counter at `initial`
   explicit ValueCounts(Count initial);

   /// Adds one to the counter of each value of `values`
   void add(RoaringContainerView values);

   /// Subtracts one from the counter of each value of `values`
   void subtract(RoaringContainerView values);

   /// Adds one to the counter of each value whose bit is set in `words`, where bit `i % 64` of word
   /// `i / 64` stands for value `i` like in a bitset container
   void addBits(std::span<const uint64_t, BITSET_CONTAINER_WORDS> words);

   /// The values below `universe_size` (at most 2^16) whose count compares to `count` as
   /// `comparison` says
   [[nodiscard]] RoaringContainer select(
      Count count,
      CountComparison comparison,
      uint32_t universe_size
   ) const;

   /// Like `select`, but writes the selected values as bits into `words` (laid out like in
   /// `addBits`). Overwrites the words that hold values below `universe_size`, with the bits of the
   /// values from `universe_size` on cleared, and leaves the later words untouched.
   void selectBits(
      Count count,
      CountComparison comparison,
      uint32_t universe_size,
      std::span<uint64_t, BITSET_CONTAINER_WORDS> words
   ) const;
};

extern template class ValueCounts<uint16_t>;
extern template class ValueCounts<uint32_t>;

/// The kernels `ValueCounts` picks between at runtime, for the bitset containers and for `select`.
/// Production code goes through `ValueCounts`, which dispatches on `common::cpuHasAvx512()`; these
/// are declared so that a test can run both over the same input and assert that they agree.
namespace detail {

template <typename Count>
using Counts = std::span<Count, CONTAINER_VALUES>;

using BitsetWords = std::span<const uint64_t, BITSET_CONTAINER_WORDS>;

/// Adds `delta` (modulo 2^bits of `Count`) to `counts[value]` for each value set in `words`
template <typename Count>
void addBitsetScalar(BitsetWords words, Counts<Count> counts, Count delta);

/// Sets bit `value % 64` of `words[value / 64]` for each value whose count compares to `count` as
/// `comparison` says, for the first `word_count` words. Does not touch the other words.
template <typename Count>
void selectScalar(
   Counts<const Count> counts,
   Count count,
   CountComparison comparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
);

#ifdef RHYDB_HAS_X86_SIMD
/// Same contract as `addBitsetScalar`. Calling this requires `common::cpuHasAvx512()`; it faults on
/// a CPU without those subsets.
template <typename Count>
void addBitsetAvx512(BitsetWords words, Counts<Count> counts, Count delta);

/// Same contract as `selectScalar`. Calling this requires `common::cpuHasAvx512()`.
template <typename Count>
void selectAvx512(
   Counts<const Count> counts,
   Count count,
   CountComparison comparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
);
#endif

}  // namespace detail

}  // namespace rhydb::roaring_util
