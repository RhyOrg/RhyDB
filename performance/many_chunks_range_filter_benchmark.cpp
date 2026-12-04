#include <chrono>
#include <memory>
#include <string>

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "rhydb/database.h"
#include "rhydb/schema/database_schema.h"

namespace {

using rhydb::Database;
using rhydb::ReferenceGenomes;
using rhydb::schema::TableName;

constexpr size_t NUM_APPENDS = 10'000;
constexpr size_t ROWS_PER_APPEND = 8;
constexpr int ITERATIONS = 20;

const std::chrono::sys_days FIRST_DAY{std::chrono::year{2000} / 1 / 1};

std::string dayToString(size_t day) {
   return fmt::format("{:%Y-%m-%d}", FIRST_DAY + std::chrono::days{day});
}

// Every append ends in a partial chunk of its own, so many small appends make a table of as many
// chunks as appends. The date column rises by one day per append and stays sorted.
std::shared_ptr<Database> setupDatabase() {
   auto database = createDatabase(
      R"(
schema:
  instanceName: many_chunks_range_filter_benchmark
  metadata:
    - name: primaryKey
      type: string
    - name: samplingDate
      type: date
  primaryKey: primaryKey
)",
      ReferenceGenomes{{}, {}}
   );

   // Every append logs a line
   const auto log_level = spdlog::get_level();
   spdlog::set_level(spdlog::level::warn);
   for (size_t append = 0; append < NUM_APPENDS; ++append) {
      std::string ndjson;
      const std::string date = dayToString(append);
      for (size_t row = 0; row < ROWS_PER_APPEND; ++row) {
         ndjson +=
            fmt::format(R"({{"primaryKey":"id_{}_{}","samplingDate":"{}"}})", append, row, date);
         ndjson += '\n';
      }
      database->appendDataFromString(TableName::getDefault().getName(), std::move(ndjson));
   }
   spdlog::set_level(log_level);
   return database;
}

void benchmarkQuery(const Database& database, const std::string& name, const std::string& filter) {
   const std::string query =
      fmt::format("data.filter({}).group(by:={{}}, aggs:={{count:=count()}})", filter);
   SPDLOG_INFO("{}: {}", name, query);

   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   std::string result;
   const Timing timing = measure(ITERATIONS, [&] {
      result = executeQuery(database, query, /*timeout_in_seconds=*/600, query_options);
   });
   SPDLOG_INFO(
      "{} over {} iterations: avg {:.1f} ms, min {:.1f} ms, result {}",
      name,
      ITERATIONS,
      timing.avg_ms,
      timing.min_ms,
      result
   );
}

std::string between(size_t first_day, size_t last_day) {
   return fmt::format(
      "samplingDate.between('{}'::date, '{}'::date)", dayToString(first_day), dayToString(last_day)
   );
}

void run() {
   std::shared_ptr<Database> database;
   const double setup_ms = elapsedMs([&] { database = setupDatabase(); });
   SPDLOG_INFO(
      "Database setup with {} chunks of {} rows in {:.2f} s",
      NUM_APPENDS,
      ROWS_PER_APPEND,
      setup_ms / 1000
   );

   // About 1% and 90% of the dates, in the middle and in the bulk of the table
   const auto narrow = between(NUM_APPENDS / 2, (NUM_APPENDS / 2) + (NUM_APPENDS / 100) - 1);
   const auto wide = between(NUM_APPENDS / 20, NUM_APPENDS - (NUM_APPENDS / 20) - 1);

   benchmarkQuery(*database, "narrow between", narrow);
   benchmarkQuery(*database, "wide between", wide);
   benchmarkQuery(*database, "negated narrow between", fmt::format("!({})", narrow));
}

}  // namespace

TEST(ManyChunksRangeFilter, sortedDateBetweenOverSmallAppends) {
   run();
}
