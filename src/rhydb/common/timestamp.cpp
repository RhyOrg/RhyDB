#include "rhydb/common/timestamp.h"

#include <chrono>
#include <cstdlib>
#include <string>

#include <fmt/format.h>

#include "rhydb/common/panic.h"

namespace rhydb::common {

Timestamp currentTimestamp() {
   const auto now = std::chrono::floor<std::chrono::microseconds>(std::chrono::system_clock::now());
   return now.time_since_epoch().count();
}

std::string timestampToString(Timestamp timestamp) {
   using std::chrono::days;
   using std::chrono::microseconds;
   const std::chrono::sys_time<microseconds> time_point{microseconds{timestamp}};
   const auto day_start = std::chrono::floor<days>(time_point);
   const std::chrono::year_month_day ymd{day_start};
   // `std::chrono::year` only covers +-32767 years, while an int64 of microseconds reaches further
   RHYDB_ASSERT(ymd.ok());
   const std::chrono::hh_mm_ss<microseconds> time_of_day{time_point - day_start};
   // Years outside 0000-9999 can be reached by a zone offset, e.g. `0000-01-01T00:00:00+01:00`.
   // ISO 8601 writes them in the expanded form, with a sign.
   const int year = static_cast<int>(ymd.year());
   std::string year_string = fmt::format("{:04}", std::abs(year));
   if (year < 0) {
      year_string.insert(0, "-");
   } else if (year > 9999) {
      year_string.insert(0, "+");
   }
   return fmt::format(
      "{}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z",
      year_string,
      static_cast<unsigned>(ymd.month()),
      static_cast<unsigned>(ymd.day()),
      time_of_day.hours().count(),
      time_of_day.minutes().count(),
      time_of_day.seconds().count(),
      time_of_day.subseconds().count()
   );
}

}  // namespace rhydb::common
