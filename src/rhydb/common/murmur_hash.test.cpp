#include "rhydb/common/murmur_hash.h"

#include <gtest/gtest.h>

#include <cstdint>

using rhydb::common::murmur64;

TEST(Murmur64, mapsZeroToZero) {
   EXPECT_EQ(murmur64(0), 0ULL);
}

TEST(Murmur64, matchesReferenceValues) {
   EXPECT_EQ(murmur64(1), 0xB456BCFC34C2CB2CULL);
   EXPECT_EQ(murmur64(2), 4233148493373801447ULL);
   EXPECT_EQ(murmur64(3), 815575690806614222ULL);
   EXPECT_EQ(murmur64(42), 9297814886316923340ULL);
   EXPECT_EQ(murmur64(UINT64_MAX), 7256831767414464289ULL);
}
