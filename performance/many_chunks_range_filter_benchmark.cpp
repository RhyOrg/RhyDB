#include <algorithm>
#include <chrono>
#include <limits>
#include <memory>
#include <sstream>
#include <string>

#include <fmt/chrono.h>
#include <fmt/format.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "rhydb/common/phylo_tree.h"
#include "rhydb/config/database_config.h"
#include "rhydb/config/runtime_config.h"
#include "rhydb/database.h"
#include "rhydb/initialize/initializer.h"
#include "rhydb/query_engine/exec_node/ndjson_sink.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/query_plan.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/reference_genomes.h"

namespace {

using rhydb::Database;
using rhydb::ReferenceGenomes;
using rhydb::common::PhyloTree;
using rhydb::config::DatabaseConfig;
using rhydb::config::RuntimeConfig;
using rhydb::initialize::Initializer;
using rhydb::query_engine::Planner;
using rhydb::query_engine::exec_node::NdjsonSink;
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
   const auto database_config = DatabaseConfig::getValidatedConfig(R"(
schema:
  instanceName: many_chunks_range_filter_benchmark
  metadata:
    - name: primaryKey
      type: string
    - name: samplingDate
      type: date
  primaryKey: primaryKey
)");

   const ReferenceGenomes reference_genomes{{}, {}};

   auto database = std::make_shared<Database>();
   database->createTable(
      TableName::getDefault(),
      Initializer::createSchemaFromConfigFiles(
         database_config,
         reference_genomes,
         PhyloTree(),
         /*without_unaligned_sequences=*/true
      )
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

std::string execute(const std::shared_ptr<Database>& database, const std::string& query) {
   auto query_plan = Planner::planSaneqlQuery(
      query, database->tables, RuntimeConfig::withDefaults().query_options, "benchmark"
   );
   std::stringstream result;
   NdjsonSink sink{&result, query_plan.results_schema};
   query_plan.executeAndWrite(sink, /*timeout_in_seconds=*/600);
   return result.str();
}

void benchmarkQuery(
   const std::shared_ptr<Database>& database,
   const std::string& name,
   const std::string& filter
) {
   const std::string query =
      fmt::format("data.filter({}).group(by:={{}}, aggs:={{count:=count()}})", filter);
   SPDLOG_INFO("{}: {}", name, query);

   double sum_ms = 0;
   double min_ms = std::numeric_limits<double>::max();
   std::string result;
   for (int i = 0; i < ITERATIONS; ++i) {
      const auto start = std::chrono::high_resolution_clock::now();
      result = execute(database, query);
      const auto end = std::chrono::high_resolution_clock::now();
      const double elapsed_ms = std::chrono::duration<double, std::milli>(end - start).count();
      sum_ms += elapsed_ms;
      min_ms = std::min(min_ms, elapsed_ms);
   }
   SPDLOG_INFO(
      "{} over {} iterations: avg {:.1f} ms, min {:.1f} ms, result {}",
      name,
      ITERATIONS,
      sum_ms / ITERATIONS,
      min_ms,
      result
   );
}

std::string between(size_t first_day, size_t last_day) {
   return fmt::format(
      "samplingDate.between('{}'::date, '{}'::date)", dayToString(first_day), dayToString(last_day)
   );
}

void run() {
   const auto setup_start = std::chrono::high_resolution_clock::now();
   const auto database = setupDatabase();
   const auto setup_end = std::chrono::high_resolution_clock::now();
   SPDLOG_INFO(
      "Database setup with {} chunks of {} rows in {:.2f} s",
      NUM_APPENDS,
      ROWS_PER_APPEND,
      std::chrono::duration<double>(setup_end - setup_start).count()
   );

   // About 1% and 90% of the dates, in the middle and in the bulk of the table
   const auto narrow = between(NUM_APPENDS / 2, NUM_APPENDS / 2 + NUM_APPENDS / 100 - 1);
   const auto wide = between(NUM_APPENDS / 20, NUM_APPENDS - NUM_APPENDS / 20 - 1);

   benchmarkQuery(database, "narrow between", narrow);
   benchmarkQuery(database, "wide between", wide);
   benchmarkQuery(database, "negated narrow between", fmt::format("!({})", narrow));
}

}  // namespace

TEST(ManyChunksRangeFilter, sortedDateBetweenOverSmallAppends) {
   run();
}
