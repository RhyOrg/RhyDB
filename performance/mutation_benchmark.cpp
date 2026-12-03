#include <memory>
#include <sstream>
#include <string>

#include <gtest/gtest.h>

#include "benchmark_utils.h"
#include "rhydb/append/table_inserter.h"
#include "sequence_generator.h"

namespace {

using rhydb::Database;
using rhydb::config::QueryOptions;

std::shared_ptr<Database> setupTestDatabase() {
   const std::string reference = buildMutationBenchmarkReference();

   auto input_buffer = openTestDataInput(MUTATION_READS_NDJSON);

   auto database = createDatabase(
      R"(
schema:
  instanceName: test
  metadata:
    - name: key
      type: string
  primaryKey: key
)",
      rhydb::ReferenceGenomes{{{"main", reference}}, {}}
   );

   database->appendData(rhydb::schema::TableName::getDefault(), input_buffer);

   return database;
}

void printClipped(const std::string& output) {
   std::istringstream iss(output);
   std::string line;
   int line_count = 0;
   int total_lines = 0;

   // Count total lines
   std::istringstream counter(output);
   while (std::getline(counter, line)) {
      total_lines++;
   }

   // Print first 5 lines
   while (std::getline(iss, line) && line_count < 5) {
      SPDLOG_INFO("{}", line);
      line_count++;
   }

   if (total_lines > 5) {
      SPDLOG_INFO("... (total {} lines)", total_lines);
   }
}

void executeMutationsAllQuery(const Database& database) {
   printClipped(executeQuery(
      database,
      "data.mutations(minProportion:=0.05, sequenceNames:={main})",
      /*timeout_in_seconds=*/3,
      QueryOptions{}
   ));
}

void executeMutationsAlmostAllQuery(const Database& database) {
   printClipped(executeQuery(
      database,
      "data.filter(!(key = '3')).mutations(minProportion:=0.05, sequenceNames:={main})",
      /*timeout_in_seconds=*/3,
      QueryOptions{}
   ));
}

void run() {
   SPDLOG_INFO("Starting micro benchmark:");

   std::shared_ptr<Database> database;
   const double setup_ms = elapsedMs([&] { database = setupTestDatabase(); });
   SPDLOG_INFO("Added all data in {:.3f} seconds", setup_ms / 1000);

   const double all_ms = elapsedMs([&] { executeMutationsAllQuery(*database); });
   SPDLOG_INFO("Finished executeMutationsAllQuery in {:.3f} seconds", all_ms / 1000);

   const double almost_all_ms = elapsedMs([&] { executeMutationsAlmostAllQuery(*database); });
   SPDLOG_INFO("Finished executeMutationsAlmostAllQuery in {:.3f} seconds", almost_all_ms / 1000);
}

}  // namespace

TEST(Mutations, allAndAlmostAllQueries) {
   run();
}
