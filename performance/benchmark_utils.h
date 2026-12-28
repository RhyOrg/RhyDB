#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <memory>
#include <numeric>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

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

/// The schema of a table described by `config_yaml`, for `Database::createTable`.
inline std::shared_ptr<rhydb::schema::TableSchema> createTableSchema(
   const std::string& config_yaml,
   rhydb::ReferenceGenomes reference_genomes
) {
   return rhydb::initialize::Initializer::createSchemaFromConfigFiles(
      rhydb::config::DatabaseConfig::getValidatedConfig(config_yaml),
      std::move(reference_genomes),
      // NOLINTNEXTLINE(readability-trailing-comma): false positive on empty brace, llvm#223646
      rhydb::common::PhyloTree{},
      /*without_unaligned_sequences=*/true
   );
}

/// Creates a database with the default table described by `config_yaml`, and without any data.
inline std::shared_ptr<rhydb::Database> createDatabase(
   const std::string& config_yaml,
   rhydb::ReferenceGenomes reference_genomes
) {
   auto database = std::make_shared<rhydb::Database>();
   database->createTable(
      rhydb::schema::TableName::getDefault(),
      createTableSchema(config_yaml, std::move(reference_genomes))
   );
   return database;
}

/// Executes the already planned `query_plan` and returns its result as NDJSON.
inline std::string executePlan(
   rhydb::query_engine::QueryPlan& query_plan,
   uint64_t timeout_in_seconds
) {
   std::stringstream result;
   rhydb::query_engine::exec_node::NdjsonSink sink{&result, query_plan.results_schema};
   query_plan.executeAndWrite(sink, timeout_in_seconds);
   return result.str();
}

/// Plans and executes the RhyQL `query` and returns its result as NDJSON. Planning is part of the
/// call, as it is for the real API. Building the options is not, so callers create them before they
/// start timing, e.g. with `RuntimeConfig::withDefaults().query_options`.
inline std::string executeQuery(
   const rhydb::Database& database,
   const std::string& query,
   uint64_t timeout_in_seconds,
   const rhydb::config::QueryOptions& query_options
) {
   auto query_plan = rhydb::query_engine::Planner::planRhyQlQuery(
      query, database.tables, query_options, "benchmark"
   );
   return executePlan(query_plan, timeout_in_seconds);
}

/// The number of rows in the NDJSON `ndjson`, as returned by `executeQuery`.
inline size_t countRows(const std::string& ndjson) {
   size_t rows = 0;
   std::stringstream stream{ndjson};
   std::string line;
   while (std::getline(stream, line)) {
      if (!line.empty()) {
         ++rows;
      }
   }
   return rows;
}

/// The wall time of one call of `function`, in milliseconds.
template <typename Function>
double elapsedMs(Function&& function) {
   const auto start = std::chrono::steady_clock::now();
   function();
   const auto end = std::chrono::steady_clock::now();
   return std::chrono::duration<double, std::milli>(end - start).count();
}

struct Timing {
   double avg_ms;
   double min_ms;
   double max_ms;
};

/// The statistics of `durations_ms`, which must not be empty.
inline Timing summarize(const std::vector<double>& durations_ms) {
   return {
      .avg_ms = std::accumulate(durations_ms.begin(), durations_ms.end(), 0.0) /
                static_cast<double>(durations_ms.size()),
      .min_ms = std::ranges::min(durations_ms),
      .max_ms = std::ranges::max(durations_ms),
   };
}

/// Calls `function` `iterations` times and returns the statistics of its wall times.
template <typename Function>
Timing measure(int iterations, Function&& function) {
   std::vector<double> durations_ms;
   durations_ms.reserve(iterations);
   for (int i = 0; i < iterations; ++i) {
      durations_ms.push_back(elapsedMs(function));
   }
   return summarize(durations_ms);
}
