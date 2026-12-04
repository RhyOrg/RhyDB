#include <memory>
#include <string>

#include <fmt/format.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "rhydb/database.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/reference_genomes.h"
#include "sequence_generator.h"

namespace {

using rhydb::Database;
using rhydb::ReferenceGenomes;
using rhydb::schema::TableName;

constexpr size_t NUM_INPUTS = 8;
constexpr int ITERATIONS = 5;

std::shared_ptr<Database> setupDatabase() {
   auto database = createDatabase(
      R"(
schema:
  instanceName: union_all_benchmark
  metadata:
    - name: primaryKey
      type: string
  primaryKey: primaryKey
)",
      ReferenceGenomes{{{"main", makeCoOccurrenceReference()}}, {}}
   );

   auto ndjson = openTestDataInput(CO_OCCURRENCE_NDJSON);
   database->appendData(TableName::getDefault(), ndjson);
   return database;
}

std::string buildUnionQuery() {
   std::string query;
   for (size_t i = 0; i < NUM_INPUTS; ++i) {
      const size_t position = 1 + (i * CO_OCCURRENCE_REFERENCE_LENGTH / NUM_INPUTS);
      const std::string input = fmt::format(
         "data.filter(hasMutation(position:={}, sequenceName:='main'))"
         ".mutations(minProportion:=0.01)",
         position
      );
      query = i == 0 ? input : fmt::format("{}.unionall({})", query, input);
   }
   return query;
}

void run() {
   std::shared_ptr<Database> database;
   const double setup_ms = elapsedMs([&] { database = setupDatabase(); });
   SPDLOG_INFO(
      "Database setup with {} sequences in {:.2f} s", CO_OCCURRENCE_NUM_SEQUENCES, setup_ms / 1000
   );

   const std::string query = buildUnionQuery();
   SPDLOG_INFO("Query: {}", query);

   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   const Timing timing = measure(ITERATIONS, [&] {
      executeQuery(*database, query, /*timeout_in_seconds=*/600, query_options);
   });
   SPDLOG_INFO(
      "unionall of {} inputs, over {} iterations: avg {:.1f} ms, min {:.1f} ms",
      NUM_INPUTS,
      ITERATIONS,
      timing.avg_ms,
      timing.min_ms
   );
}

}  // namespace

TEST(UnionAll, independentInputsOverSyntheticSequences) {
   run();
}
