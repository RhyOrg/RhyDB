#include "rhydb/common/timestamp.h"

#include <chrono>

#include <fmt/format.h>

#include "rhydb/common/panic.h"

namespace rhydb::common {

std::string timestampToString(Timestamp timestamp) {
   using std::chrono::days;
   using std::chrono::microseconds;
   const std::chrono::sys_time<microseconds> time_point{microseconds{timestamp}};
   const auto day_start = std::chrono::floor<days>(time_point);
   const std::chrono::year_month_day ymd{day_start};
   // `std::chrono::year` only covers +-32767 years, while an int64 of microseconds reaches further
   RHYDB_ASSERT(ymd.ok());
   const std::chrono::hh_mm_ss<microseconds> time_of_day{time_point - day_start};
   return fmt::format(
      "{:04}-{:02}-{:02}T{:02}:{:02}:{:02}.{:06}Z",
      static_cast<int>(ymd.year()),
      static_cast<unsigned>(ymd.month()),
      static_cast<unsigned>(ymd.day()),
      time_of_day.hours().count(),
      time_of_day.minutes().count(),
      time_of_day.seconds().count(),
      time_of_day.subseconds().count()
   );
}

}  // namespace rhydb::common
