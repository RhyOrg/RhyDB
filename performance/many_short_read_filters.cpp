#include <memory>
#include <string>

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "rhydb/append/table_inserter.h"
#include "rhydb/schema/database_schema.h"
#include "sequence_generator.h"

using rhydb::Database;

namespace {

constexpr size_t DEFAULT_QUERY_COUNT = 10'000;

struct TestDatabaseResult {
   std::shared_ptr<Database> database;
   size_t reference_length;
};

TestDatabaseResult setupTestDatabase() {
   std::string reference = readReferenceFromFile();
   SPDLOG_INFO("Read reference sequence of length {}", reference.size());
   const size_t ref_length = reference.size();

   auto input_file = openTestDataInput(SHORT_READ_LARGE_NDJSON);
   SPDLOG_INFO("Reading short read NDJSON data from {}", SHORT_READ_LARGE_NDJSON);

   auto database = initializeDatabaseWithShortReadSchema(reference);
   database->appendData(rhydb::schema::TableName::getDefault(), input_file);

   return {.database = database, .reference_length = ref_length};
}

void executeAllQueries(
   const std::shared_ptr<Database>& database,
   size_t reference_length,
   size_t query_count = DEFAULT_QUERY_COUNT
) {
   ShortReadQueryGenerator query_gen(reference_length);
   for (size_t query_num = 1; query_num <= query_count; ++query_num) {
      if (query_num % 1000 == 0) {
         SPDLOG_INFO("Executing query number {}", query_num);
      }
      executeQuery(
         *database,
         query_gen.generateQuery(),
         /*timeout_in_seconds=*/20,
         rhydb::config::QueryOptions{}
      );
   }
}

void run() {
   SPDLOG_INFO("Building database for benchmark:");

   auto [database, reference_length] = setupTestDatabase();

   SPDLOG_INFO("Starting full query set benchmark ({} queries):", DEFAULT_QUERY_COUNT);
   const double duration_ms = elapsedMs([&] { executeAllQueries(database, reference_length); });
   SPDLOG_INFO("Finished full query set in {:.3f} seconds", duration_ms / 1000);
}

}  // namespace

TEST(ManyShortReadFilters, fullQuerySetOverFiveMillionReads) {
   run();
}
