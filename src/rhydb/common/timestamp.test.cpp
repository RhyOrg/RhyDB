#include "rhydb/common/timestamp.h"

#include <chrono>

#include <gtest/gtest.h>

using rhydb::common::currentTimestamp;
using rhydb::common::timestampToString;

TEST(Timestamp, currentTimestampIsMicrosecondsSinceTheEpoch) {
   using std::chrono::microseconds;
   using std::chrono::system_clock;
   const auto before = std::chrono::floor<microseconds>(system_clock::now());
   const auto now = currentTimestamp();
   const auto after = std::chrono::floor<microseconds>(system_clock::now());
   EXPECT_LE(before.time_since_epoch().count(), now);
   EXPECT_LE(now, after.time_since_epoch().count());
}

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

TEST(Timestamp, padsYearsBelow1000) {
   // 0001-01-01T00:00:00Z and 0999-12-31T23:59:59.999999Z
   EXPECT_EQ(timestampToString(-62'135'596'800'000'000), "0001-01-01T00:00:00.000000Z");
   EXPECT_EQ(timestampToString(-30'610'224'000'000'001), "0999-12-31T23:59:59.999999Z");
}

TEST(Timestamp, formatsTheLastInstantWithAFourDigitYear) {
   // 9999-12-31T23:59:59.999999Z
   EXPECT_EQ(timestampToString(253'402'300'799'999'999), "9999-12-31T23:59:59.999999Z");
}

TEST(Timestamp, formatsYearZeroWithFourDigits) {
   // 0000-01-01T00:00:00Z and 0000-12-31T23:59:59.999999Z
   EXPECT_EQ(timestampToString(-62'167'219'200'000'000), "0000-01-01T00:00:00.000000Z");
   EXPECT_EQ(timestampToString(-62'135'596'800'000'001), "0000-12-31T23:59:59.999999Z");
}

TEST(Timestamp, formatsYearsBeforeYearZeroInTheExpandedForm) {
   // -0001-12-31T23:59:59.999999Z, the last instant before year 0000
   EXPECT_EQ(timestampToString(-62'167'219'200'000'001), "-0001-12-31T23:59:59.999999Z");
   // -0001-01-01T00:00:00Z
   EXPECT_EQ(timestampToString(-62'198'755'200'000'000), "-0001-01-01T00:00:00.000000Z");
}

TEST(Timestamp, formatsYearsAfter9999InTheExpandedForm) {
   // +10000-01-01T00:00:00Z, the first instant after year 9999
   EXPECT_EQ(timestampToString(253'402'300'800'000'000), "+10000-01-01T00:00:00.000000Z");
}

TEST(Timestamp, formatsLeapDays) {
   // 2024-02-29T12:00:00Z
   EXPECT_EQ(timestampToString(1'709'208'000'000'000), "2024-02-29T12:00:00.000000Z");
}
