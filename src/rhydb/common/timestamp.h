#pragma once

#include <cstdint>
#include <string>

namespace rhydb::common {

/// A point in time: microseconds since 1970-01-01T00:00:00 UTC. This is the physical value of an
/// Arrow `timestamp[us, UTC]`.
using Timestamp = int64_t;

/// The current wall-clock time, truncated to microseconds
Timestamp currentTimestamp();

/// ISO 8601 in UTC with always six fractional digits, e.g. `2026-12-16T09:03:15.123456Z`
std::string timestampToString(Timestamp timestamp);

}  // namespace rhydb::common
