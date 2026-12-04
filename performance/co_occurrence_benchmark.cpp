// Measurement-only benchmark for a co-occurrence query, expressed on the SaneQL interface.
//
// It builds a database of random sequences and times the end-to-end planning + execution of a
// `map({s := main.at(p)}) | group(by:={...}, aggs:={count()})` query through the regular Planner.
// There is deliberately no before/after comparison in here: run this benchmark on a branch WITHOUT
// the co-occurrence optimization to get the baseline number, and again WITH it to get the optimized
// number. Because the query is unchanged, the two runs are directly comparable.

#include <array>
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

// --- Benchmark parameters ---

// Six 1-based positions to co-group on. The dataset shape (reference length, sequence count,
// mutation rate) lives with the generator in sequence_generator.h.
constexpr std::array<size_t, 6> POSITIONS{5, 10, 20, 30, 40, 50};
constexpr int ITERATIONS = 5;

std::shared_ptr<Database> setupDatabase(const std::string& reference) {
   auto database = createDatabase(
      R"(
schema:
  instanceName: co_occurrence_benchmark
  metadata:
    - name: primaryKey
      type: string
  primaryKey: primaryKey
)",
      rhydb::ReferenceGenomes{{{"main", reference}}, {}}
   );

   auto ndjson = openTestDataInput(CO_OCCURRENCE_NDJSON);
   database->appendData(rhydb::schema::TableName::getDefault(), ndjson);
   return database;
}

std::string buildQuery() {
   std::string assignments;
   std::string group_keys;
   for (size_t i = 0; i < POSITIONS.size(); ++i) {
      if (i > 0) {
         assignments += ", ";
         group_keys += ", ";
      }
      assignments += fmt::format("s{} := main.at({})", i, POSITIONS.at(i));
      group_keys += fmt::format("s{}", i);
   }
   return fmt::format(
      "data.map({{{}}}).group(by:={{{}}}, aggs:={{count:=count()}})", assignments, group_keys
   );
}

void run() {
   const std::string reference = makeCoOccurrenceReference();

   SPDLOG_INFO(
      "Co-occurrence query benchmark: {} sequences, reference length {}, mutation rate {}, {} "
      "positions",
      CO_OCCURRENCE_NUM_SEQUENCES,
      CO_OCCURRENCE_REFERENCE_LENGTH,
      CO_OCCURRENCE_MUTATION_RATE,
      POSITIONS.size()
   );

   std::shared_ptr<Database> database;
   const double setup_ms = elapsedMs([&] { database = setupDatabase(reference); });
   SPDLOG_INFO("Database setup in {:.2f} s", setup_ms / 1000);

   const std::string query = buildQuery();
   SPDLOG_INFO("Query: {}", query);

   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   size_t result_rows = 0;
   const Timing timing = measure(ITERATIONS, [&] {
      result_rows =
         countRows(executeQuery(*database, query, /*timeout_in_seconds=*/600, query_options));
   });

   SPDLOG_INFO("Result rows: {}", result_rows);
   SPDLOG_INFO(
      "Query execution over {} iterations: avg {:.1f} ms, min {:.1f} ms",
      ITERATIONS,
      timing.avg_ms,
      timing.min_ms
   );
}

}  // namespace

TEST(CoOccurrence, groupByOverSyntheticSequences) {
   run();
}
