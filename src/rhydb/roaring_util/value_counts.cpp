#include "rhydb/roaring_util/value_counts.h"

#include <cstddef>
#include <cstdint>
#include <span>
#include <type_traits>

#include <roaring/roaring.hh>

// RHYDB_HAS_X86_SIMD is defined by rhydb/common/cpu_features.h, which the header includes.
#ifdef RHYDB_HAS_X86_SIMD
#include <immintrin.h>
#endif

#include "rhydb/common/panic.h"
#include "rhydb/roaring_util/container_access.h"

namespace rhydb::roaring_util {

namespace detail {

template <typename Count>
void addBitsetScalar(BitsetWords words, Counts<Count> counts, Count delta) {
   for (size_t word = 0; word < BITSET_CONTAINER_WORDS; ++word) {
      const uint64_t bits = words[word];
      if (bits == 0) {
         continue;
      }
      Count* word_counts = &counts[word * 64];
      // Branch-free, so that compilers vectorize it
      for (size_t bit = 0; bit < 64; ++bit) {
         word_counts[bit] += static_cast<Count>(static_cast<Count>((bits >> bit) & 1U) * delta);
      }
   }
}

namespace {

template <CountComparison COMPARISON, typename Count>
void selectScalarWith(
   Counts<const Count> counts,
   Count count,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
) {
   for (size_t word = 0; word < word_count; ++word) {
      const Count* word_counts = &counts[word * 64];
      uint64_t bits = 0;
      for (size_t bit = 0; bit < 64; ++bit) {
         const bool selected = COMPARISON == CountComparison::EQUAL ? word_counts[bit] == count
                                                                    : word_counts[bit] >= count;
         bits |= static_cast<uint64_t>(selected) << bit;
      }
      words[word] = bits;
   }
}

}  // namespace

template <typename Count>
void selectScalar(
   Counts<const Count> counts,
   Count count,
   CountComparison comparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
) {
   RHYDB_ASSERT_LE(word_count, BITSET_CONTAINER_WORDS);
   if (comparison == CountComparison::EQUAL) {
      selectScalarWith<CountComparison::EQUAL>(counts, count, words, word_count);
   } else {
      selectScalarWith<CountComparison::AT_LEAST>(counts, count, words, word_count);
   }
}

#ifdef RHYDB_HAS_X86_SIMD

// The AVX-512 kernels are plain functions rather than templates: GCC does not apply the `target`
// attribute to function templates, and then refuses to inline the intrinsics into them.
namespace {

// AVX-512 versions of `addBitsetScalar`: the bits of the container are the masks of masked
// additions, 32 (`uint16_t`) or 16 (`uint32_t`) counters per instruction.

__attribute__((target("avx512f,avx512bw"))) void addBitsetAvx512Of16Bits(
   BitsetWords words,
   Counts<uint16_t> counts,
   uint16_t delta
) {
   const __m512i deltas = _mm512_set1_epi16(static_cast<int16_t>(delta));
   for (size_t word = 0; word < BITSET_CONTAINER_WORDS; ++word) {
      const uint64_t bits = words[word];
      if (bits == 0) {
         continue;
      }
      for (size_t part = 0; part < 2; ++part) {
         uint16_t* part_counts = &counts[(word * 64) + (part * 32)];
         const auto mask = static_cast<__mmask32>(bits >> (part * 32));
         const __m512i current = _mm512_loadu_si512(part_counts);
         _mm512_storeu_si512(part_counts, _mm512_mask_add_epi16(current, mask, current, deltas));
      }
   }
}

__attribute__((target("avx512f,avx512bw"))) void addBitsetAvx512Of32Bits(
   BitsetWords words,
   Counts<uint32_t> counts,
   uint32_t delta
) {
   const __m512i deltas = _mm512_set1_epi32(static_cast<int32_t>(delta));
   for (size_t word = 0; word < BITSET_CONTAINER_WORDS; ++word) {
      const uint64_t bits = words[word];
      if (bits == 0) {
         continue;
      }
      for (size_t part = 0; part < 4; ++part) {
         uint32_t* part_counts = &counts[(word * 64) + (part * 16)];
         const auto mask = static_cast<__mmask16>(bits >> (part * 16));
         const __m512i current = _mm512_loadu_si512(part_counts);
         _mm512_storeu_si512(part_counts, _mm512_mask_add_epi32(current, mask, current, deltas));
      }
   }
}

// AVX-512 versions of `selectScalar`: one unsigned comparison of 32 or 16 counters per instruction

__attribute__((target("avx512f,avx512bw"))) void selectAvx512Of16Bits(
   Counts<const uint16_t> counts,
   uint16_t count,
   bool equal,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
) {
   const __m512i wanted = _mm512_set1_epi16(static_cast<int16_t>(count));
   for (size_t word = 0; word < word_count; ++word) {
      uint64_t bits = 0;
      for (size_t part = 0; part < 2; ++part) {
         const __m512i current = _mm512_loadu_si512(&counts[(word * 64) + (part * 32)]);
         const uint64_t mask = equal ? _mm512_cmpeq_epu16_mask(current, wanted)
                                     : _mm512_cmpge_epu16_mask(current, wanted);
         bits |= mask << (part * 32);
      }
      words[word] = bits;
   }
}

__attribute__((target("avx512f,avx512bw"))) void selectAvx512Of32Bits(
   Counts<const uint32_t> counts,
   uint32_t count,
   bool equal,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
) {
   const __m512i wanted = _mm512_set1_epi32(static_cast<int32_t>(count));
   for (size_t word = 0; word < word_count; ++word) {
      uint64_t bits = 0;
      for (size_t part = 0; part < 4; ++part) {
         const __m512i current = _mm512_loadu_si512(&counts[(word * 64) + (part * 16)]);
         const uint64_t mask = equal ? _mm512_cmpeq_epu32_mask(current, wanted)
                                     : _mm512_cmpge_epu32_mask(current, wanted);
         bits |= mask << (part * 16);
      }
      words[word] = bits;
   }
}

}  // namespace

template <typename Count>
void addBitsetAvx512(BitsetWords words, Counts<Count> counts, Count delta) {
   static_assert(std::is_same_v<Count, uint16_t> || std::is_same_v<Count, uint32_t>);
   if constexpr (std::is_same_v<Count, uint16_t>) {
      addBitsetAvx512Of16Bits(words, counts, delta);
   } else {
      addBitsetAvx512Of32Bits(words, counts, delta);
   }
}

template <typename Count>
void selectAvx512(
   Counts<const Count> counts,
   Count count,
   CountComparison comparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words,
   size_t word_count
) {
   static_assert(std::is_same_v<Count, uint16_t> || std::is_same_v<Count, uint32_t>);
   RHYDB_ASSERT_LE(word_count, BITSET_CONTAINER_WORDS);
   const bool equal = comparison == CountComparison::EQUAL;
   if constexpr (std::is_same_v<Count, uint16_t>) {
      selectAvx512Of16Bits(counts, count, equal, words, word_count);
   } else {
      selectAvx512Of32Bits(counts, count, equal, words, word_count);
   }
}

#endif

}  // namespace detail

namespace {

template <typename Count>
void addBitset(detail::BitsetWords words, detail::Counts<Count> counts, Count delta) {
#ifdef RHYDB_HAS_X86_SIMD
   if (common::cpuHasAvx512()) {
      detail::addBitsetAvx512(words, counts, delta);
      return;
   }
#endif
   detail::addBitsetScalar(words, counts, delta);
}

template <typename Count>
void addValues(RoaringContainerView values, detail::Counts<Count> counts, Count delta) {
   if (values.empty()) {
      return;
   }
   const auto container = detail::ContainerAccess::header(values);
   switch (container.getTypecode()) {
      case BITSET_CONTAINER_TYPE: {
         const auto* bitset =
            static_cast<const roaring::internal::bitset_container_t*>(container.get());
         addBitset(detail::BitsetWords{bitset->words, BITSET_CONTAINER_WORDS}, counts, delta);
         return;
      }
      case ARRAY_CONTAINER_TYPE: {
         const auto* array =
            static_cast<const roaring::internal::array_container_t*>(container.get());
         for (const uint16_t value :
              std::span{array->array, static_cast<size_t>(array->cardinality)}) {
            counts[value] += delta;
         }
         return;
      }
      case RUN_CONTAINER_TYPE: {
         const auto* run = static_cast<const roaring::internal::run_container_t*>(container.get());
         for (const auto& range : std::span{run->runs, static_cast<size_t>(run->n_runs)}) {
            // A run holds the values from `value` to `value + length`, both included
            const size_t end = size_t{range.value} + range.length + 1;
            for (size_t value = range.value; value < end; ++value) {
               counts[value] += delta;
            }
         }
         return;
      }
      default:
         detail::unreachableTypecode(container.getTypecode());
   }
}

}  // namespace

template <typename Count>
ValueCounts<Count>::ValueCounts(Count initial)
    : counts(CONTAINER_VALUES, initial) {}

template <typename Count>
void ValueCounts<Count>::add(RoaringContainerView values) {
   addValues(values, detail::Counts<Count>{counts.data(), CONTAINER_VALUES}, Count{1});
}

template <typename Count>
void ValueCounts<Count>::subtract(RoaringContainerView values) {
   // Adding the largest value of `Count` subtracts one, modulo 2^bits
   addValues(
      values, detail::Counts<Count>{counts.data(), CONTAINER_VALUES}, static_cast<Count>(~Count{0})
   );
}

template <typename Count>
void ValueCounts<Count>::addBits(std::span<const uint64_t, BITSET_CONTAINER_WORDS> words) {
   addBitset(words, detail::Counts<Count>{counts.data(), CONTAINER_VALUES}, Count{1});
}

template <typename Count>
RoaringContainer ValueCounts<Count>::select(
   Count count,
   CountComparison comparison,
   uint32_t universe_size
) const {
   return RoaringContainer::bitsetFilledBy([&](std::span<uint64_t, BITSET_CONTAINER_WORDS> words) {
      selectBits(count, comparison, universe_size, words);
   });
}

template <typename Count>
void ValueCounts<Count>::selectBits(
   Count count,
   CountComparison comparison,
   uint32_t universe_size,
   std::span<uint64_t, BITSET_CONTAINER_WORDS> words
) const {
   RHYDB_ASSERT_LE(universe_size, CONTAINER_VALUES);
   const detail::Counts<const Count> all_counts{counts.data(), CONTAINER_VALUES};
   const size_t word_count = (size_t{universe_size} + 63) / 64;
#ifdef RHYDB_HAS_X86_SIMD
   if (common::cpuHasAvx512()) {
      detail::selectAvx512(all_counts, count, comparison, words, word_count);
   } else {
      detail::selectScalar(all_counts, count, comparison, words, word_count);
   }
#else
   detail::selectScalar(all_counts, count, comparison, words, word_count);
#endif
   if (universe_size % 64 != 0) {
      words[word_count - 1] &= (uint64_t{1} << (universe_size % 64)) - 1;
   }
}

template class ValueCounts<uint16_t>;
template class ValueCounts<uint32_t>;

namespace detail {

template void addBitsetScalar(BitsetWords, Counts<uint16_t>, uint16_t);
template void addBitsetScalar(BitsetWords, Counts<uint32_t>, uint32_t);
template void selectScalar(
   Counts<const uint16_t>,
   uint16_t,
   CountComparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS>,
   size_t
);
template void selectScalar(
   Counts<const uint32_t>,
   uint32_t,
   CountComparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS>,
   size_t
);
#ifdef RHYDB_HAS_X86_SIMD
template void addBitsetAvx512(BitsetWords, Counts<uint16_t>, uint16_t);
template void addBitsetAvx512(BitsetWords, Counts<uint32_t>, uint32_t);
template void selectAvx512(
   Counts<const uint16_t>,
   uint16_t,
   CountComparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS>,
   size_t
);
template void selectAvx512(
   Counts<const uint32_t>,
   uint32_t,
   CountComparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS>,
   size_t
);
#endif

}  // namespace detail

}  // namespace rhydb::roaring_util
