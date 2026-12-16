#include <array>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <gtest/gtest.h>
#include <spdlog/spdlog.h>

#include "benchmark_utils.h"
#include "sequence_generator.h"

namespace {

using rhydb::Database;

// Times `nOf` filters by the density of the rows its children match, by the number of children and
// by `n`. Each child is `nucleotideEquals(position, 'T')` on a position of one band of the dataset
// (see writeNOfDensityNdjson), so all children of a query match rows of the same density,
// independently of each other.

struct NOfCase {
   size_t child_count;
   uint32_t number_of_matchers;
   /// Every other child is negated
   bool with_negated_children;
};

// Few children, many children with n close to 0 and with n in the middle, and negated children
constexpr auto CASES = std::to_array<NOfCase>({
   {.child_count = 2, .number_of_matchers = 1, .with_negated_children = false},
   {.child_count = 7, .number_of_matchers = 3, .with_negated_children = false},
   {.child_count = 16, .number_of_matchers = 8, .with_negated_children = false},
   {.child_count = 100, .number_of_matchers = 1, .with_negated_children = false},
   {.child_count = 100, .number_of_matchers = 50, .with_negated_children = false},
   {.child_count = 100, .number_of_matchers = 50, .with_negated_children = true},
   {.child_count = 1000, .number_of_matchers = 1, .with_negated_children = false},
   {.child_count = 1000, .number_of_matchers = 2, .with_negated_children = false},
   {.child_count = 1000, .number_of_matchers = 500, .with_negated_children = false},
});

constexpr int ITERATIONS = 10;

/// `data.filter(nOf(n, {...}, matchExactly:=true))`, counted, with children on the first
/// `child_count` positions of `band`
std::string buildQuery(size_t band, const NOfCase& nof_case) {
   std::vector<std::string> children;
   children.reserve(nof_case.child_count);
   for (size_t idx = 0; idx < nof_case.child_count; ++idx) {
      const size_t position = (band * NOF_DENSITY_BAND_LENGTH) + idx + 1;
      const bool negated = nof_case.with_negated_children && idx % 2 == 1;
      children.push_back(
         fmt::format(
            "{}nucleotideEquals(position:={}, symbol:='T', sequenceName:='main')",
            negated ? "!" : "",
            position
         )
      );
   }
   return fmt::format(
      "data.filter(nOf({}, {{{}}}, matchExactly:=true)).group(by:={{}}, aggs:={{count:=count()}})",
      nof_case.number_of_matchers,
      fmt::join(children, ", ")
   );
}

std::shared_ptr<Database> loadDatabase() {
   SPDLOG_INFO("Loading {}...", NOF_DENSITY_NDJSON);
   auto ndjson = openTestDataInput(NOF_DENSITY_NDJSON);
   auto database = initializeDatabaseWithFullSequenceSchema(makeNOfDensityReference());
   database->appendData(rhydb::schema::TableName::getDefault(), ndjson);
   SPDLOG_INFO("Database with {} sequences ready.", NOF_DENSITY_SEQUENCE_COUNT);
   return database;
}

void run() {
   const auto database = loadDatabase();
   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   SPDLOG_INFO(
      "Exactly-n-of over {} sequences, {} iterations per case",
      NOF_DENSITY_SEQUENCE_COUNT,
      ITERATIONS
   );
   for (size_t band = 0; band < NOF_DENSITY_BANDS.size(); ++band) {
      SPDLOG_INFO("=== Children matching {} of the rows ===", NOF_DENSITY_BANDS.at(band));
      for (const auto& nof_case : CASES) {
         const std::string query = buildQuery(band, nof_case);
         // Printed so that runs of different implementations can be compared
         std::string result;
         const Timing timing = measure(ITERATIONS, [&] {
            result = executeQuery(*database, query, /*timeout_in_seconds=*/600, query_options);
         });
         SPDLOG_INFO(
            "  {:>4} children{}, n={:>3}: avg={:8.2f}ms  min={:8.2f}ms  max={:8.2f}ms  result={}",
            nof_case.child_count,
            nof_case.with_negated_children ? " (half negated)" : "               ",
            nof_case.number_of_matchers,
            timing.avg_ms,
            timing.min_ms,
            timing.max_ms,
            result.substr(0, result.find('\n'))
         );
      }
   }
}

}  // namespace

TEST(NOfDensity, exactlyNOfByChildDensity) {
   run();
}
