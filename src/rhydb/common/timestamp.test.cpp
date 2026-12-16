#include "rhydb/common/timestamp.h"

#include <gtest/gtest.h>

using rhydb::common::timestampToString;

TEST(Timestamp, formatsTheEpoch) {
   EXPECT_EQ(timestampToString(0), "1970-01-01T00:00:00.000000Z");
}

TEST(Timestamp, alwaysHasSixFractionalDigits) {
   EXPECT_EQ(timestampToString(1), "1970-01-01T00:00:00.000001Z");
   EXPECT_EQ(timestampToString(500'000), "1970-01-01T00:00:00.500000Z");
   EXPECT_EQ(timestampToString(1'797'411'795'123'456), "2026-12-16T09:03:15.123456Z");
}

TEST(Timestamp, formatsTimesBeforeTheEpoch) {
   EXPECT_EQ(timestampToString(-1), "1969-12-31T23:59:59.999999Z");
   EXPECT_EQ(timestampToString(-86'400'000'000), "1969-12-31T00:00:00.000000Z");
}

TEST(Timestamp, formatsLeapDays) {
   // 2024-02-29T12:00:00Z
   EXPECT_EQ(timestampToString(1'709'208'000'000'000), "2024-02-29T12:00:00.000000Z");
}
