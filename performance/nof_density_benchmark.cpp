#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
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
   bool with_negated_children = false;
   /// Skipped for dense children, where `main` takes hours with n in the middle of 10 000 children
   bool sparse_only = false;
};

struct NOfSuite {
   std::string_view title;
   std::string_view dataset;
   NOfDensityLayout layout;
   std::vector<NOfCase> cases;
   bool match_exactly;
   int iterations;
};

/// Densities from which on `sparse_only` cases are skipped
constexpr double DENSE = 0.1;

/// `data.filter(nOf(n, {...}, matchExactly:=...))`, counted, with children on the first
/// `child_count` positions of `band`
std::string buildQuery(const NOfSuite& suite, size_t band, const NOfCase& nof_case) {
   std::vector<std::string> children;
   children.reserve(nof_case.child_count);
   for (size_t idx = 0; idx < nof_case.child_count; ++idx) {
      const size_t position = (band * suite.layout.band_length) + idx + 1;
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
      "data.filter(nOf({}, {{{}}}, matchExactly:={})).group(by:={{}}, aggs:={{count:=count()}})",
      nof_case.number_of_matchers,
      fmt::join(children, ", "),
      suite.match_exactly
   );
}

std::shared_ptr<Database> loadDatabase(const NOfSuite& suite) {
   SPDLOG_INFO("Loading {}...", suite.dataset);
   auto ndjson = openTestDataInput(suite.dataset);
   auto database = initializeDatabaseWithFullSequenceSchema(suite.layout.reference());
   database->appendData(rhydb::schema::TableName::getDefault(), ndjson);
   SPDLOG_INFO("Database with {} sequences ready.", suite.layout.sequence_count);
   return database;
}

void run(const NOfSuite& suite) {
   const auto database = loadDatabase(suite);
   const auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
   SPDLOG_INFO(
      "{} over {} sequences, {} iterations per case",
      suite.title,
      suite.layout.sequence_count,
      suite.iterations
   );
   for (size_t band = 0; band < suite.layout.densities.size(); ++band) {
      const double density = suite.layout.densities.at(band);
      SPDLOG_INFO("=== Children matching {} of the rows ===", density);
      for (const auto& nof_case : suite.cases) {
         if (nof_case.sparse_only && density >= DENSE) {
            continue;
         }
         const std::string query = buildQuery(suite, band, nof_case);
         // Printed so that runs of different implementations can be compared
         std::string result;
         const Timing timing = measure(suite.iterations, [&] {
            result = executeQuery(*database, query, /*timeout_in_seconds=*/3600, query_options);
         });
         SPDLOG_INFO(
            "  {:>5} children{}, n={:>5}: avg={:9.2f}ms  min={:9.2f}ms  max={:9.2f}ms  result={}",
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

// Few children, many children with n close to 0 and with n in the middle, and negated children
TEST(NOfDensity, exactlyNOfByChildDensity) {
   run({
      .title = "Exactly-n-of",
      .dataset = NOF_DENSITY_NDJSON,
      .layout = nofDensityLayout(),
      .cases =
         {
            {.child_count = 2, .number_of_matchers = 1},
            {.child_count = 7, .number_of_matchers = 3},
            {.child_count = 16, .number_of_matchers = 8},
            {.child_count = 100, .number_of_matchers = 1},
            {.child_count = 100, .number_of_matchers = 50},
            {.child_count = 100, .number_of_matchers = 50, .with_negated_children = true},
            {.child_count = 1000, .number_of_matchers = 1},
            {.child_count = 1000, .number_of_matchers = 2},
            {.child_count = 1000, .number_of_matchers = 500},
         },
      .match_exactly = true,
      .iterations = 10,
   });
}

// Up to 30 000 children, like a mutation profile over a whole genome. At least rather than exactly,
// which compiles to two thresholds and is limited to 10 000 filter nodes.
TEST(NOfDensity, atLeastNOfWithManyChildren) {
   run({
      .title = "At-least-n-of with many children",
      .dataset = NOF_DENSITY_WIDE_NDJSON,
      .layout = nofDensityWideLayout(),
      .cases =
         {
            {.child_count = 3'000, .number_of_matchers = 2},
            {.child_count = 3'000, .number_of_matchers = 30},
            {.child_count = 3'000, .number_of_matchers = 1'500, .sparse_only = true},
            {.child_count = 10'000, .number_of_matchers = 2},
            {.child_count = 10'000, .number_of_matchers = 100},
            {.child_count = 10'000, .number_of_matchers = 5'000, .sparse_only = true},
            {.child_count = 30'000, .number_of_matchers = 2},
            {.child_count = 30'000, .number_of_matchers = 300},
            {
               .child_count = 30'000,
               .number_of_matchers = 300,
               .with_negated_children = true,
               .sparse_only = true,
            },
            {.child_count = 30'000, .number_of_matchers = 15'000, .sparse_only = true},
         },
      .match_exactly = false,
      .iterations = 3,
   });
}
