// Measurement-only benchmark comparing query engine implementations on one fixed synthetic
// database.
//
// It only uses APIs that the Arrow Acero engine (main), the pull-based and the push-based engine
// all provide (Database::createTable / appendData, Planner::planSaneqlQuery,
// QueryPlan::executeAndWrite with an NdjsonSink), so the same file can be copied into a checkout
// of each and the numbers compared directly. Each query is timed from planning to the last byte
// written to the sink, whose NDJSON goes to a discarding stream that counts the rows and hashes
// them order-independently, so results can be compared across engines.
//
// Environment variables:
//   RHYDB_BENCH_SCALE        factor on all table sizes (default 1.0)
//   RHYDB_BENCH_ITERATIONS   timed runs per query, after one warm-up run (default 5)
//   RHYDB_BENCH_PARALLELISM  comma-separated `QueryOptions::parallelism` values to run all queries
//                            with (default "0"); ignored by engines without that option
//   RHYDB_BENCH_FILTER       only run queries whose name contains this substring
//   RHYDB_BENCH_OUT          also append the result rows as TSV to this file
//
// Run: build/Release/performance/rhydb_benchmark --gtest_filter='QueryEngineComparison.*'

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <fstream>
#include <functional>
#include <memory>
#include <random>
#include <sstream>
#include <streambuf>
#include <string>
#include <string_view>
#include <vector>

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
#include "rhydb/storage/reference_genomes.h"
#include "sequence_generator.h"

namespace {

using rhydb::Database;
using rhydb::query_engine::Planner;
using rhydb::schema::TableName;

constexpr size_t BASE_DATA_ROWS = 2'000'000;
constexpr size_t OTHER_EVERY_NTH_KEY = 10;
constexpr size_t BASE_SEQUENCE_ROWS = 20'000;
constexpr size_t NUM_COUNTRIES = 200;
constexpr size_t NUM_DIVISIONS = 20'000;
constexpr size_t NUM_CATEGORIES = 50;
constexpr size_t MUTATIONS_PER_SEQUENCE = 30;
constexpr size_t MAX_N_RUN = 300;
// Positions where the sequences vary a lot, so that grouping by / filtering on them is meaningful
constexpr std::array<size_t, 3> VARIANT_SITES{1000, 15000, 29000};
constexpr size_t FULL_SEQUENCE_OUTPUT_ROWS = 2'000;

std::string envOr(const char* name, std::string_view fallback) {
   const char* value = std::getenv(name);  // NOLINT(concurrency-mt-unsafe)
   return value == nullptr ? std::string{fallback} : std::string{value};
}

/// A discarding stream buffer that counts the NDJSON lines written to it and sums their hashes,
/// which makes the hash independent of the row order.
class HashingNullBuffer : public std::streambuf {
   std::string current_line;
   uint64_t rows = 0;
   uint64_t hash_sum = 0;

   void finishLine() {
      hash_sum += std::hash<std::string_view>{}(current_line);
      ++rows;
      current_line.clear();
   }

  protected:
   int_type overflow(int_type character) override {
      if (character == traits_type::eof()) {
         return traits_type::not_eof(character);
      }
      if (character == '\n') {
         finishLine();
      } else {
         current_line.push_back(static_cast<char>(character));
      }
      return character;
   }

   std::streamsize xsputn(const char* data, std::streamsize count) override {
      std::string_view remaining{data, static_cast<size_t>(count)};
      while (!remaining.empty()) {
         const size_t newline = remaining.find('\n');
         if (newline == std::string_view::npos) {
            current_line.append(remaining);
            break;
         }
         current_line.append(remaining.substr(0, newline));
         finishLine();
         remaining.remove_prefix(newline + 1);
      }
      return count;
   }

  public:
   [[nodiscard]] uint64_t getRows() const { return rows; }
   [[nodiscard]] uint64_t getHash() const { return hash_sum; }
};

std::shared_ptr<rhydb::schema::TableSchema> makeSchema(
   const std::string& yaml,
   rhydb::ReferenceGenomes reference_genomes
) {
   auto database_config = rhydb::config::DatabaseConfig::getValidatedConfig(yaml);
   return rhydb::initialize::Initializer::createSchemaFromConfigFiles(
      database_config,
      std::move(reference_genomes),
      // NOLINTNEXTLINE(readability-trailing-comma): false positive on empty brace, llvm#223646
      rhydb::common::PhyloTree{},
      /*without_unaligned_sequences=*/true
   );
}

std::string maybeNull(bool is_null, const std::string& json_value) {
   return is_null ? "null" : json_value;
}

/// `data`: the metadata table. `other`: every 10th key of `data`, for joins.
void appendMetadataTables(Database& database, size_t data_rows) {
   std::mt19937 random{1234};  // NOLINT(bugprone-random-generator-seed)
   std::uniform_real_distribution<double> unit(0.0, 1.0);
   std::uniform_int_distribution<size_t> division_distribution(0, NUM_DIVISIONS - 1);
   std::uniform_int_distribution<int> age_distribution(0, 99);
   std::uniform_int_distribution<int> day_distribution(0, (4 * 365) - 1);
   std::uniform_int_distribution<size_t> category_distribution(0, NUM_CATEGORIES - 1);
   std::uniform_int_distribution<int> score_distribution(0, 1000);
   constexpr double NULL_PROBABILITY = 0.05;

   std::stringstream data_ndjson;
   std::stringstream other_ndjson;
   for (size_t row = 0; row < data_rows; ++row) {
      // A skewed country distribution: a few countries hold most rows
      const double country_draw = unit(random);
      const auto country =
         static_cast<size_t>(country_draw * country_draw * static_cast<double>(NUM_COUNTRIES));
      const int days = day_distribution(random);
      const int year = 2020 + (days / 365);
      const int day_of_year = days % 365;
      const int month = 1 + ((day_of_year / 31) % 12);
      const int day = 1 + (day_of_year % 28);
      data_ndjson
         << fmt::format(
               R"({{"key":"K{:07}","country":{},"division":{},"age":{},"qc":{},"date":{}}})",
               row,
               maybeNull(unit(random) < NULL_PROBABILITY, fmt::format("\"C{:03}\"", country)),
               maybeNull(
                  unit(random) < NULL_PROBABILITY,
                  fmt::format("\"D{:05}\"", division_distribution(random))
               ),
               maybeNull(
                  unit(random) < NULL_PROBABILITY, fmt::format("{}", age_distribution(random))
               ),
               maybeNull(unit(random) < NULL_PROBABILITY, fmt::format("{:.3f}", unit(random))),
               maybeNull(
                  unit(random) < NULL_PROBABILITY,
                  fmt::format("\"{}-{:02}-{:02}\"", year, month, day)
               )
            )
         << '\n';
      if (row % OTHER_EVERY_NTH_KEY == 0) {
         other_ndjson << fmt::format(
                            R"({{"okey":"K{:07}","category":"G{:02}","score":{}}})",
                            row,
                            category_distribution(random),
                            score_distribution(random)
                         )
                      << '\n';
      }
   }
   database.appendData(TableName::getDefault(), data_ndjson);
   database.appendData(TableName{"other"}, other_ndjson);
}

/// `seqs`: full-length sequences against the example dataset's reference, each with a few random
/// mutations, a run of Ns and highly variable `VARIANT_SITES`.
void appendSequenceTable(Database& database, const std::string& reference, size_t sequence_rows) {
   std::mt19937 random{42};  // NOLINT(bugprone-random-generator-seed)
   std::uniform_int_distribution<size_t> position_distribution(0, reference.size() - 1);
   std::uniform_int_distribution<size_t> symbol_distribution(0, 3);
   std::uniform_int_distribution<size_t> n_run_distribution(0, MAX_N_RUN);
   std::uniform_int_distribution<size_t> country_distribution(0, NUM_COUNTRIES - 1);
   std::uniform_int_distribution<size_t> variant_distribution(0, 9);
   constexpr std::string_view SYMBOLS = "ACGT";
   constexpr std::string_view VARIANT_SYMBOLS = "ACGTN";

   std::stringstream ndjson;
   std::string sequence;
   for (size_t row = 0; row < sequence_rows; ++row) {
      sequence = reference;
      for (size_t mutation = 0; mutation < MUTATIONS_PER_SEQUENCE; ++mutation) {
         sequence[position_distribution(random)] = SYMBOLS[symbol_distribution(random)];
      }
      for (const size_t site : VARIANT_SITES) {
         const size_t draw = variant_distribution(random);
         if (draw < VARIANT_SYMBOLS.size()) {
            sequence[site - 1] = VARIANT_SYMBOLS[draw];
         }
      }
      const size_t n_start = position_distribution(random);
      const size_t n_end = std::min(reference.size(), n_start + n_run_distribution(random));
      std::fill(
         sequence.begin() + static_cast<std::ptrdiff_t>(n_start),
         sequence.begin() + static_cast<std::ptrdiff_t>(n_end),
         'N'
      );
      ndjson
         << fmt::format(
               R"({{"skey":"S{:06}","scountry":"C{:03}","sidx":{},"main":{{"sequence":"{}","insertions":[]}}}})",
               row,
               country_distribution(random),
               row,
               sequence
            )
         << '\n';
   }
   database.appendData(TableName{"seqs"}, ndjson);
}

std::shared_ptr<Database> setupDatabase(const std::string& reference, double scale) {
   auto database = std::make_shared<Database>();
   database->createTable(
      TableName::getDefault(),
      makeSchema(
         R"(
schema:
  instanceName: bench
  metadata:
    - name: key
      type: string
    - name: country
      type: string
      generateIndex: true
    - name: division
      type: string
    - name: age
      type: int
    - name: qc
      type: float
    - name: date
      type: date
  primaryKey: key
)",
         rhydb::ReferenceGenomes{{}, {}}
      )
   );
   database->createTable(
      TableName{"other"},
      makeSchema(
         R"(
schema:
  instanceName: bench
  metadata:
    - name: okey
      type: string
    - name: category
      type: string
    - name: score
      type: int
  primaryKey: okey
)",
         rhydb::ReferenceGenomes{{}, {}}
      )
   );
   database->createTable(
      TableName{"seqs"},
      makeSchema(
         R"(
schema:
  instanceName: bench
  metadata:
    - name: skey
      type: string
    - name: scountry
      type: string
      generateIndex: true
    - name: sidx
      type: int
  primaryKey: skey
)",
         rhydb::ReferenceGenomes{{{"main", reference}}, {}}
      )
   );
   appendMetadataTables(
      *database, static_cast<size_t>(static_cast<double>(BASE_DATA_ROWS) * scale)
   );
   appendSequenceTable(
      *database, reference, static_cast<size_t>(static_cast<double>(BASE_SEQUENCE_ROWS) * scale)
   );
   return database;
}

struct NamedQuery {
   std::string name;
   std::string query;
};

std::vector<NamedQuery> benchmarkQueries() {
   return {
      // 1. Storage-pushed filters, then count
      {
         .name = "q01a_count_indexed_eq",
         .query = "data.filter(country = 'C007').group(by:={}, aggs:={n:=count()})",
      },
      {
         .name = "q01b_count_range",
         .query =
            "data.filter(age > 50 && date >= '2022-06-01'::date).group(by:={}, aggs:={n:=count()})",
      },
      // 2. A filter on a computed column (not pushable into storage) + grouped aggregate
      {
         .name = "q02_mapfilter_group_agg",
         .query =
            "data.map({agef := age::float}).filter(agef < 40.0)"
            ".group(by:={country}, aggs:={n:=count(), s:=sum(age), lo:=min(qc), hi:=max(date)})",
      },
      // 3. High-cardinality group by
      {
         .name = "q03a_group_division_20k",
         .query = "data.group(by:={division}, aggs:={n:=count()})",
      },
      {.name = "q03b_group_key_2m", .query = "data.group(by:={key}, aggs:={n:=count()})"},
      // 4. Map with expressions over all rows + project to the sink
      {
         .name = "q04_map_concat_cast_project",
         .query = "data.map({label := concat(concat(country, '/'), division), a := age::string, "
                  "k3 := key.at(3)}).project({key, label, a, k3})",
      },
      // 5. Full output of metadata columns
      {.name = "q05_full_output", .query = "data.project({key, country, division, age, qc, date})"},
      // 6. Top-k and a full sort
      {.name = "q06a_topk10", .query = "data.order(by:={qc.desc(), key}).limit(10)"},
      {
         .name = "q06b_full_sort",
         .query = "data.project({key, division}).order(by:={division, key})",
      },
      // 7. Joins
      {
         .name = "q07a_join_count",
         .query = "join(data, other, key = okey).group(by:={}, aggs:={n:=count()})",
      },
      {
         .name = "q07b_join_output",
         .query = "join(data.project({key, country, age}), other.project({okey, category, score}), "
                  "key = okey)",
      },
      // 8. Union of two filtered scans + aggregate
      {
         .name = "q08_union_group",
         .query = "unionall(data.filter(country = 'C001').project({country, age}), "
                  "data.filter(age > 90).project({country, age}))"
                  ".group(by:={country}, aggs:={n:=count(), s:=sum(age)})",
      },
      // 9. Early stop
      {.name = "q09_limit10", .query = "data.limit(10)"},
      // 10. Sequences
      {
         .name = "q10a_seq_at_map",
         .query =
            fmt::format("seqs.map({{s := main.at({})}}).project({{skey, s}})", VARIANT_SITES[1]),
      },
      {
         .name = "q10b_seq_group_by_at",
         .query =
            fmt::format("seqs.group(by:={{main[{}]}}, aggs:={{n:=count()}})", VARIANT_SITES[1]),
      },
      {
         .name = "q10c_seq_filter_mapped_at",
         .query = fmt::format(
            "seqs.map({{s := main.at({}), k2 := skey.at(6)}}).filter(s = 'A' && k2 = '1')"
            ".group(by:={{}}, aggs:={{n:=count()}})",
            VARIANT_SITES[0]
         ),
      },
      {
         .name = "q10d_seq_full_output",
         .query = fmt::format(
            "seqs.filter(sidx < {}).project({{skey, main}})", FULL_SEQUENCE_OUTPUT_ROWS
         ),
      },
      // 11. Modified sequences and sequence filters on intermediate results (engines without
      // withMutation() / native sequence filters report an error)
      {
         .name = "q11a_seq_modify_at",
         .query = fmt::format(
            "seqs.map({{s := main.withMutation('{}T')}}).map({{a := s.at({}), b := s.at({})}})"
            ".project({{skey, a, b}})",
            VARIANT_SITES[1],
            VARIANT_SITES[1],
            VARIANT_SITES[0]
         ),
      },
      {
         .name = "q11b_seq_modify_full_output",
         .query = fmt::format(
            "seqs.filter(sidx < {}).map({{s := main.withMutation('{}T').withMutation('{}N')}})"
            ".project({{skey, s}})",
            FULL_SEQUENCE_OUTPUT_ROWS,
            VARIANT_SITES[1],
            VARIANT_SITES[2]
         ),
      },
      {
         .name = "q11c_seq_filter_above_join",
         .query = fmt::format(
            "join(seqs.project({{skey, main}}), seqs.map({{k := skey}}).project({{k}}), skey = k)"
            ".filter(nucleotideEquals(position:={}, symbol:='A', sequenceName:='main') || "
            "nucleotideEquals(position:={}, symbol:='C', sequenceName:='main'))"
            ".group(by:={{}}, aggs:={{n:=count()}})",
            VARIANT_SITES[1],
            VARIANT_SITES[0]
         ),
      },
      // The same filter as at() comparisons (`at()` is native, the comparison Arrow's)
      {
         .name = "q11d_seq_at_filter_above_join",
         .query = fmt::format(
            "join(seqs.project({{skey, main}}), seqs.map({{k := skey}}).project({{k}}), skey = k)"
            ".filter(main[{}] = 'A' || main[{}] = 'C')"
            ".group(by:={{}}, aggs:={{n:=count()}})",
            VARIANT_SITES[1],
            VARIANT_SITES[0]
         ),
      },
   };
}

template <typename Options>
void setParallelism(Options& options, size_t parallelism) {
   if constexpr (requires { options.parallelism; }) {
      options.parallelism = parallelism;
   }
}

struct RunResult {
   double ms;
   uint64_t rows;
   uint64_t hash;
};

RunResult runQuery(
   const std::shared_ptr<Database>& database,
   const std::string& query,
   const rhydb::config::QueryOptions& query_options
) {
   HashingNullBuffer buffer;
   std::ostream output{&buffer};
   const auto start = std::chrono::steady_clock::now();
   auto query_plan = Planner::planSaneqlQuery(query, database->tables, query_options, "bench");
   rhydb::query_engine::exec_node::NdjsonSink sink{&output, query_plan.results_schema};
   query_plan.executeAndWrite(sink, /*timeout_in_seconds=*/600);
   output.flush();
   const auto end = std::chrono::steady_clock::now();
   return {
      .ms = std::chrono::duration<double, std::milli>(end - start).count(),
      .rows = buffer.getRows(),
      .hash = buffer.getHash(),
   };
}

}  // namespace

TEST(QueryEngineComparison, syntheticQueries) {
   const double scale = std::stod(envOr("RHYDB_BENCH_SCALE", "1.0"));
   const int iterations = std::stoi(envOr("RHYDB_BENCH_ITERATIONS", "5"));
   const std::string filter = envOr("RHYDB_BENCH_FILTER", "");
   const std::string out_path = envOr("RHYDB_BENCH_OUT", "");
   std::vector<size_t> parallelisms;
   {
      std::stringstream list{envOr("RHYDB_BENCH_PARALLELISM", "0")};
      std::string item;
      while (std::getline(list, item, ',')) {
         parallelisms.push_back(std::stoul(item));
      }
   }

   const std::string reference = readReferenceFromFile();
   const auto setup_start = std::chrono::steady_clock::now();
   const auto database = setupDatabase(reference, scale);
   SPDLOG_INFO(
      "Database setup (scale {}) in {:.1f} s",
      scale,
      std::chrono::duration<double>(std::chrono::steady_clock::now() - setup_start).count()
   );

   std::ofstream out_file;
   if (!out_path.empty()) {
      out_file.open(out_path, std::ios::app);
   }
   for (const size_t parallelism : parallelisms) {
      auto query_options = rhydb::config::RuntimeConfig::withDefaults().query_options;
      setParallelism(query_options, parallelism);
      for (const auto& [name, query] : benchmarkQueries()) {
         if (!filter.empty() && !name.contains(filter)) {
            continue;
         }
         std::string line;
         try {
            const RunResult warm_up = runQuery(database, query, query_options);
            std::vector<double> times;
            for (int i = 0; i < iterations; ++i) {
               const RunResult result = runQuery(database, query, query_options);
               times.push_back(result.ms);
               if (result.rows != warm_up.rows) {
                  SPDLOG_WARN("{}: row count differs between runs", name);
               }
            }
            std::ranges::sort(times);
            const double median =
               times.size() % 2 == 1
                  ? times[times.size() / 2]
                  : (times[(times.size() / 2) - 1] + times[times.size() / 2]) / 2;
            line = fmt::format(
               "RESULT\tp={}\t{}\t{:.2f}\t{:.2f}\t{}\t{:016x}",
               parallelism,
               name,
               median,
               times.front(),
               warm_up.rows,
               warm_up.hash
            );
         } catch (const std::exception& exception) {
            line = fmt::format(
               "RESULT\tp={}\t{}\tERROR\t{}",
               parallelism,
               name,
               std::string{exception.what()}.substr(0, 200)
            );
         }
         fmt::println("{}", line);
         std::fflush(stdout);
         if (out_file.is_open()) {
            out_file << line << '\n' << std::flush;
         }
      }
   }
}
