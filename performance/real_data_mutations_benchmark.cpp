// Benchmarks run against real wastewater short-read data (see dataset note below):
//   * coverageGroupByOverWastewaterReads: co-occurrence group over the ~141 real SARS-CoV-2
//     mutation positions in performance/mutations.csv.
//   * bareCountGroupByOverWastewaterReads: a bare `count()` group-by
//   * coverageFilterOverWastewaterReads: count the reads covering a position, filtered by
//     `!nucleotideEquals(..., symbol := 'N')`, which evaluates the covered rows leaf of its plan
// Both share a single ingested database via the RealDataMutations test fixture.
//
// The co-occurrence benchmark is the one for the HorizontalCoverageIndex coverage-scan
// optimization. That
// win only appears on *short reads with partial coverage*: each read covers a small genome window,
// so most of the 141 grouped positions are "not covered" for any given read, and the per-2^16-chunk
// coverage envelopes let the query skip the chunks that cannot cover a queried position.
//
// The input is a fixed slice of a few whole samples from the GenSpectrum W-ASAP wastewater dataset
// (the RhyDB instance behind db.wasap.genspectrum.org), in RhyDB ingest format. It is declared in
// performance/CMakeLists.txt via benchmark_dataset() and materialized under localTestData/ by the
// `benchmark_data` build target (a public, credential-free, sha256-verified download), which
// `make generateTestData` builds.

#include <cctype>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "rhydb/common/input_stream_wrapper.h"
#include "rhydb/database.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/reference_genomes.h"
#include "sequence_generator.h"

namespace {

using rhydb::Database;

constexpr int ITERATIONS = 5;

// Every maximal run of digits in mutations.csv is a 1-based position (e.g. "C21T" -> 21).
std::vector<uint32_t> readMutationPositions(const std::string& path) {
   std::ifstream input{path};
   if (!input) {
      throw std::runtime_error(fmt::format("could not open {}", path));
   }
   const std::string content{
      std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>()
   };
   std::vector<uint32_t> positions;
   for (size_t i = 0; i < content.size();) {
      if (std::isdigit(static_cast<unsigned char>(content[i])) == 0) {
         ++i;
         continue;
      }
      uint32_t value = 0;
      while (i < content.size() && std::isdigit(static_cast<unsigned char>(content[i])) != 0) {
         value = (value * 10) + static_cast<uint32_t>(content[i] - '0');
         ++i;
      }
      positions.push_back(value);
   }
   return positions;
}

std::string buildQuery(const std::vector<uint32_t>& positions) {
   std::string assignments;
   std::string group_keys;
   for (size_t i = 0; i < positions.size(); ++i) {
      if (i > 0) {
         assignments += ", ";
         group_keys += ", ";
      }
      assignments += fmt::format("s{} := main.at({})", i, positions.at(i));
      group_keys += fmt::format("s{}", i);
   }
   return fmt::format(
      "data.map({{{}}}).group(by:={{{}}}, aggs:={{count:=count()}})", assignments, group_keys
   );
}

std::shared_ptr<Database> makeEmptyDatabase() {
   // Only the `main` nucleotide sequence is needed for the mutation query; the (real) SARS-CoV-2
   // reference is the one bundled with the example dataset, which the W-ASAP data is aligned to.
   return createDatabase(
      R"(
schema:
  instanceName: real_data_mutations_benchmark
  metadata:
    - name: readId
      type: string
  primaryKey: readId
)",
      rhydb::ReferenceGenomes{{{"main", readReferenceFromFile()}}, {}}
   );
}

// `.zst` input; InputStreamWrapper decompresses on the fly, so nothing is written uncompressed to
// disk. The reads are already position-sorted, so plain (unclustered) ingestion lands same-window
// reads in the same 2^16 chunk, giving the tight per-chunk coverage envelopes the query relies on.
std::shared_ptr<Database> ingest() {
   auto database = makeEmptyDatabase();
   const auto dataset = benchmarkDataPath(WASAP_MUTATION_COVERAGE_ZST);
   if (!std::filesystem::exists(dataset)) {
      throw std::runtime_error(
         fmt::format(
            "Could not find {}. Prepare benchmark data first with `make generateTestData`.",
            dataset.string()
         )
      );
   }
   const auto input = rhydb::InputStreamWrapper::openFileWithEndingLookup(dataset);

   const double ingest_ms = elapsedMs([&] {
      database->appendData(rhydb::schema::TableName::getDefault(), input.getInputStream());
   });
   SPDLOG_INFO("Ingested {} in {:.2f} s", dataset.string(), ingest_ms / 1000);
   return database;
}

/// Runs `query` ITERATIONS times, logging avg/min wall time and the result row count.
void timeQuery(const std::string& label, const std::string& query, const Database& database) {
   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   size_t result_rows = 0;
   const Timing timing = measure(ITERATIONS, [&] {
      result_rows =
         countRows(executeQuery(database, query, /*timeout_in_seconds=*/600, query_options));
   });

   SPDLOG_INFO("[{}] Result rows: {}", label, result_rows);
   SPDLOG_INFO(
      "[{}] Query execution over {} iterations: avg {:.1f} ms, min {:.1f} ms",
      label,
      ITERATIONS,
      timing.avg_ms,
      timing.min_ms
   );
}

// Ingesting the wastewater dataset takes a while, so both benchmarks in this file share a single
// ingested database via the test suite fixture.
class RealDataMutations : public ::testing::Test {
  protected:
   static void SetUpTestSuite() {
      if (database == nullptr) {
         database = ingest();
      }
   }

   static void TearDownTestSuite() { database.reset(); }

   static std::shared_ptr<Database> database;
};

std::shared_ptr<Database> RealDataMutations::database;

}  // namespace

TEST_F(RealDataMutations, coverageGroupByOverWastewaterReads) {
   const auto positions = readMutationPositions("performance/mutations.csv");
   SPDLOG_INFO("Loaded {} mutation positions from performance/mutations.csv", positions.size());
   timeQuery("coverageGroupBy", buildQuery(positions), *database);
}

TEST_F(RealDataMutations, bareCountGroupByOverWastewaterReads) {
   timeQuery("bareCount", "data.group(by := {}, aggs := {n := count()})", *database);
}

TEST_F(RealDataMutations, coverageFilterOverWastewaterReads) {
   // Positions spread over the genome, so chunks of every kind (not covering, partially covering,
   // fully covering the position) are exercised
   for (const uint32_t position : {241U, 3037U, 14408U, 23403U, 28881U}) {
      timeQuery(
         fmt::format("coverageFilter@{}", position),
         fmt::format(
            "data.filter(!nucleotideEquals(position := {}, symbol := 'N', sequenceName := 'main'))"
            ".group(by := {{}}, aggs := {{n := count()}})",
            position
         ),
         *database
      );
   }
}
