#include "rhydb/roaring_util/value_counts.h"

#include <cstddef>
#include <cstdint>
#include <random>
#include <span>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rhydb/roaring_util/roaring_container.h"

namespace rhydb::roaring_util {
namespace {

/// A container holding each value below `universe_size` with probability `density`
RoaringContainer randomContainer(std::mt19937& rng, double density, uint32_t universe_size) {
   std::bernoulli_distribution holds(density);
   RoaringContainer container;
   for (uint32_t value = 0; value < universe_size; ++value) {
      if (holds(rng)) {
         container.add(static_cast<uint16_t>(value));
      }
   }
   return container;
}

/// A run container holding `[start, end)`
RoaringContainer runContainer(uint32_t start, uint32_t end) {
   RoaringContainer container = RoaringContainer::ofRange(start, end);
   container.runOptimizeAndShrink();
   return container;
}

template <typename Count>
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void expectCountsOfEveryContainerType() {
   std::mt19937 rng{1933};  // NOLINT(bugprone-random-generator-seed): reproducible
   constexpr uint32_t UNIVERSE_SIZE = 20'000;
   std::vector<RoaringContainer> added;
   added.push_back(randomContainer(rng, 0.001, UNIVERSE_SIZE));
   added.push_back(randomContainer(rng, 0.5, UNIVERSE_SIZE));
   added.push_back(randomContainer(rng, 0.9, UNIVERSE_SIZE));
   added.push_back(runContainer(100, 15'000));
   added.emplace_back();
   std::vector<RoaringContainer> subtracted;
   subtracted.push_back(randomContainer(rng, 0.01, UNIVERSE_SIZE));
   subtracted.push_back(randomContainer(rng, 0.7, UNIVERSE_SIZE));
   subtracted.push_back(runContainer(5'000, UNIVERSE_SIZE));
   ASSERT_EQ(added[0].getType(), ContainerType::ARRAY);
   ASSERT_EQ(added[1].getType(), ContainerType::BITSET);
   ASSERT_EQ(added[3].getType(), ContainerType::RUN);

   // Start at the number of subtracted containers, like `Threshold` does for negated children
   ValueCounts<Count> counts(static_cast<Count>(subtracted.size()));
   std::vector<int> expected(UNIVERSE_SIZE, static_cast<int>(subtracted.size()));
   for (const auto& container : added) {
      counts.add(RoaringContainerView{container});
      for (const uint16_t value : RoaringContainerView{container}) {
         ++expected[value];
      }
   }
   for (const auto& container : subtracted) {
      counts.subtract(RoaringContainerView{container});
      for (const uint16_t value : RoaringContainerView{container}) {
         --expected[value];
      }
   }

   // A universe that is not a multiple of 64 values, so that the last word is masked
   constexpr uint32_t SELECTED_UNIVERSE_SIZE = UNIVERSE_SIZE - 7;
   for (int count = 0; std::cmp_less_equal(count, added.size() + subtracted.size()); ++count) {
      for (const auto comparison : {CountComparison::EQUAL, CountComparison::AT_LEAST}) {
         const RoaringContainer selected =
            counts.select(static_cast<Count>(count), comparison, SELECTED_UNIVERSE_SIZE);
         std::vector<uint16_t> expected_values;
         for (uint32_t value = 0; value < SELECTED_UNIVERSE_SIZE; ++value) {
            const int value_count = expected[value];
            if (
               comparison == CountComparison::EQUAL ? value_count == count : value_count >= count
            ) {
               expected_values.push_back(static_cast<uint16_t>(value));
            }
         }
         const RoaringContainerView view{selected};
         const std::vector<uint16_t> actual_values(view.begin(), RoaringContainerView::end());
         EXPECT_EQ(actual_values, expected_values)
            << "count " << count << ", equal " << (comparison == CountComparison::EQUAL);
      }
   }
}

TEST(ValueCounts, countsTheValuesOfEveryContainerTypeIn16Bits) {
   expectCountsOfEveryContainerType<uint16_t>();
}

TEST(ValueCounts, countsTheValuesOfEveryContainerTypeIn32Bits) {
   expectCountsOfEveryContainerType<uint32_t>();
}

TEST(ValueCounts, selectsNothingFromAnEmptyUniverse) {
   const ValueCounts<uint16_t> counts(0);
   EXPECT_TRUE(counts.select(0, CountComparison::AT_LEAST, 0).empty());
}

// ---- Kernels ----

template <typename Count>
using AddBitset = void (*)(detail::BitsetWords, detail::Counts<Count>, Count);

template <typename Count>
using Select = void (*)(
   detail::Counts<const Count>,
   Count,
   CountComparison,
   std::span<uint64_t, BITSET_CONTAINER_WORDS>,
   size_t
);

/// Runs `add_bitset` and `select` over random input and compares them with the scalar kernels,
/// for an increment and a decrement and for both comparisons
template <typename Count>
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void expectKernelsMatchScalar(AddBitset<Count> add_bitset, Select<Count> select) {
   std::mt19937_64 rng{1903};  // NOLINT(bugprone-random-generator-seed): reproducible
   std::vector<uint64_t> words(BITSET_CONTAINER_WORDS);
   for (auto& word : words) {
      word = rng();
   }
   words[3] = 0;
   words[4] = ~uint64_t{0};
   const detail::BitsetWords bitset_words{words.data(), BITSET_CONTAINER_WORDS};

   std::vector<Count> initial(CONTAINER_VALUES);
   for (auto& count : initial) {
      count = static_cast<Count>(rng() % 4);
   }
   for (const Count delta : {Count{1}, static_cast<Count>(~Count{0})}) {
      std::vector<Count> expected = initial;
      std::vector<Count> actual = initial;
      detail::addBitsetScalar<Count>(
         bitset_words, detail::Counts<Count>{expected.data(), CONTAINER_VALUES}, delta
      );
      add_bitset(bitset_words, detail::Counts<Count>{actual.data(), CONTAINER_VALUES}, delta);
      EXPECT_EQ(actual, expected) << "delta " << delta;

      for (const auto comparison : {CountComparison::EQUAL, CountComparison::AT_LEAST}) {
         for (const Count count : {Count{0}, Count{1}, Count{2}, Count{4}}) {
            // The last word must stay untouched
            constexpr size_t WORD_COUNT = BITSET_CONTAINER_WORDS - 1;
            std::vector<uint64_t> expected_words(BITSET_CONTAINER_WORDS, 0x5555);
            std::vector<uint64_t> actual_words(BITSET_CONTAINER_WORDS, 0x5555);
            const detail::Counts<const Count> counts{expected.data(), CONTAINER_VALUES};
            detail::selectScalar<Count>(
               counts,
               count,
               comparison,
               std::span<uint64_t, BITSET_CONTAINER_WORDS>{
                  expected_words.data(), BITSET_CONTAINER_WORDS
               },
               WORD_COUNT
            );
            select(
               counts,
               count,
               comparison,
               std::span<uint64_t, BITSET_CONTAINER_WORDS>{
                  actual_words.data(), BITSET_CONTAINER_WORDS
               },
               WORD_COUNT
            );
            EXPECT_EQ(actual_words, expected_words) << "count " << count;
            EXPECT_EQ(actual_words.back(), 0x5555U);
         }
      }
   }
}

TEST(ValueCountsKernels, scalarAddsTheSetBits) {
   std::vector<uint64_t> words(BITSET_CONTAINER_WORDS, 0);
   words[1] = 0b101;
   words[BITSET_CONTAINER_WORDS - 1] = uint64_t{1} << 63;
   std::vector<uint16_t> counts(CONTAINER_VALUES, 7);
   detail::addBitsetScalar<uint16_t>(
      detail::BitsetWords{words.data(), BITSET_CONTAINER_WORDS},
      detail::Counts<uint16_t>{counts.data(), CONTAINER_VALUES},
      static_cast<uint16_t>(~uint16_t{0})
   );
   std::vector<uint16_t> expected(CONTAINER_VALUES, 7);
   expected[64] = 6;
   expected[66] = 6;
   expected[CONTAINER_VALUES - 1] = 6;
   EXPECT_EQ(counts, expected);
}

// The AVX-512 kernels can only run where the CPU supports them; elsewhere (e.g. Apple Silicon) this
// reports as skipped. It is the only check of those kernels, so make sure it runs somewhere.
TEST(ValueCountsKernels, avx512MatchesScalar) {
#ifndef RHYDB_HAS_X86_SIMD
   GTEST_SKIP() << "this build has no x86 SIMD path, so there are no AVX-512 kernels to compare";
#else
   if (!common::cpuHasAvx512()) {
      GTEST_SKIP() << "CPU lacks avx512f/avx512bw, so the AVX-512 kernels cannot be executed here";
   }
   expectKernelsMatchScalar<uint16_t>(
      detail::addBitsetAvx512<uint16_t>, detail::selectAvx512<uint16_t>
   );
   expectKernelsMatchScalar<uint32_t>(
      detail::addBitsetAvx512<uint32_t>, detail::selectAvx512<uint32_t>
   );
#endif
}

}  // namespace
}  // namespace rhydb::roaring_util
