#include "rhydb/common/murmur_hash.h"

#include <gtest/gtest.h>

#include <cstdint>

using rhydb::common::murmur64;

namespace {
constexpr uint64_t SEED = 0x9E3779B97F4A7C15ULL;
}  // namespace

TEST(Murmur64, doesNotMapZeroToZero) {
   EXPECT_NE(murmur64(0), 0ULL);
}

// murmur64(value) is the plain MurmurHash3 finalizer of value ^ SEED, so these are its reference
// values for 0 and 1.
TEST(Murmur64, isFinalizerOfValueXorSeed) {
   EXPECT_EQ(murmur64(SEED), 0ULL);
   EXPECT_EQ(murmur64(1 ^ SEED), 0xB456BCFC34C2CB2CULL);
}

TEST(Murmur64, matchesReferenceValues) {
   EXPECT_EQ(murmur64(0), 11286133854226296554ULL);
   EXPECT_EQ(murmur64(1), 2717770620714153248ULL);
   EXPECT_EQ(murmur64(2), 17939916851854735301ULL);
   EXPECT_EQ(murmur64(42), 3250621881602310087ULL);
   EXPECT_EQ(murmur64(UINT64_MAX), 4383717382385014336ULL);
}
