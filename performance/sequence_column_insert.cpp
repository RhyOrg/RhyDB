#include <string>

#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "rhydb/database.h"
#include "rhydb/schema/database_schema.h"
#include "sequence_generator.h"

namespace {

// Ingest full-length sequences with realistic N runs through the regular appendData path (NDJSON ->
// column-group builder -> sequence column), measuring the end-to-end append time. The dataset is
// generated once by `make generateTestData` (writeNRunSequenceNdjson).
void run() {
   const std::string reference = readReferenceFromFile();
   SPDLOG_INFO("reference length {}", reference.size());

   auto database = initializeDatabaseWithFullSequenceSchema(reference);
   auto input = openTestDataInput(SEQUENCE_COLUMN_NDJSON);

   const double append_ms =
      elapsedMs([&] { database->appendData(rhydb::schema::TableName::getDefault(), input); });

   SPDLOG_INFO("sequences appended: {}", SEQUENCE_COLUMN_SEQUENCE_COUNT);
   SPDLOG_INFO("appendData:         {:.1f} ms", append_ms);
}

}  // namespace

TEST(SequenceColumnInsert, appendSequencesWithNRuns) {
   run();
}
