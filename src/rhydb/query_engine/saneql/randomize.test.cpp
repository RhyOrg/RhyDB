#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using nlohmann::json;

using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const auto DATA_JSON = R"(
[
  {
    "key": "id1",
    "col": "A",
    "float_value": null,
    "segment1": null,
    "unaligned_segment1": null,
    "gene1": null
  },
  {
    "key": "id2",
    "col": "B",
    "float_value": null,
    "segment1": null,
    "unaligned_segment1": null,
    "gene1": null
  },
  {
    "key": "id3",
    "col": "A",
    "float_value": null,
    "segment1": null,
    "unaligned_segment1": null,
    "gene1": null
  },
  {
    "key": "id4",
    "col": "B",
    "float_value": null,
    "segment1": null,
    "unaligned_segment1": null,
    "gene1": null
  },
  {
    "key": "id5",
    "col": "A",
    "float_value": null,
    "segment1": null,
    "unaligned_segment1": null,
    "gene1": null
  }
]
)";

const std::vector<json> DATA = json::parse(DATA_JSON);

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
    - name: "key"
      type: "string"
    - name: "col"
      type: "string"
  primaryKey: "key"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "A"}},
   {{"gene1", "*"}},
};

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
};

// The order of RANDOMIZE_SEED, which the scenarios with the same effective seed must reproduce
const auto SEED_1231_ORDER = R"([{"key": "id3"},
          {"key": "id4"},
          {"key": "id1"},
          {"key": "id5"},
          {"key": "id2"}])";

const QueryTestScenario RANDOMIZE_SEED = {
   .name = "RANDOMIZE_SEED",
   .query = "data.project(key).randomize(seed:=1231)",
   .expected_query_result = json::parse(SEED_1231_ORDER),
};

const QueryTestScenario RANDOMIZE_INDEPENDENT_ON_COL_NUMS = {
   .name = "RANDOMIZE_INDEPENDENT_ON_COL_NUMS",
   .query = "data.project({key, col}).randomize(seed:=1231)",
   .expected_query_result = json::parse(
      R"(
[{"col":"A","key":"id3"},
{"col":"B","key":"id4"},
{"col":"A","key":"id1"},
{"col":"A","key":"id5"},
{"col":"B","key":"id2"}]
)"
   ),
};

const QueryTestScenario RANDOMIZE_INDEPENDENT_ON_BATCH_SIZE = {
   .name = "RANDOMIZE_INDEPENDENT_ON_BATCH_SIZE",
   .query = "data.project(key).randomize(seed:=1231)",
   .expected_query_result = json::parse(SEED_1231_ORDER),
   .query_options = rhydb::config::QueryOptions{.materialization_cutoff = 2},
};

const QueryTestScenario DIFFERENT_RANDOMIZE_SEED_DIFFERENT_RESULT = {
   .name = "DIFFERENT_RANDOMIZE_SEED_DIFFERENT_RESULT",
   .query = "data.project(key).randomize(seed:=12312)",
   .expected_query_result = json::parse(
      R"([{"key": "id5"},
          {"key": "id4"},
          {"key": "id3"},
          {"key": "id1"},
          {"key": "id2"}])"
   ),
};

const QueryTestScenario EXPLICIT_DO_NOT_RANDOMIZE = {
   .name = "EXPLICIT_DO_NOT_RANDOMIZE",
   .query = "data.project(key)",
   .expected_query_result = json::parse(
      R"([{"key": "id1"},
          {"key": "id2"},
          {"key": "id3"},
          {"key": "id4"},
          {"key": "id5"}])"
   ),
};

const QueryTestScenario AGGREGATE_RANDOMIZE = {
   .name = "AGGREGATE_RANDOMIZE",
   .query = "data.group(by:={key},aggs:={count:=count()}).randomize(seed:=12321)",
   .expected_query_result = json::parse(
      R"([
{"count": 1, "key": "id5"},
{"count": 1, "key": "id4"},
{"count": 1, "key": "id3"},
{"count": 1, "key": "id2"},
{"count": 1, "key": "id1"}
])"
   ),
};

const QueryTestScenario ORDER_BY_PRECEDENCE = {
   .name = "ORDER_BY_PRECEDENCE",
   .query = "data.project({key, col}).randomize(seed:=12321).order(by:={col})",
   .expected_query_result = json::parse(
      R"([
{"key": "id5", "col": "A"},
{"key": "id3", "col": "A"},
{"key": "id1", "col": "A"},
{"key": "id4", "col": "B"},
{"key": "id2", "col": "B"}
])"
   ),
};

const QueryTestScenario ORDER_BY_AGGREGATE_RANDOMIZE = {
   .name = "ORDER_BY_AGGREGATE_RANDOMIZE",
   .query = "data.group(by:={col},aggs:={count:=count()}).randomize().order(by:={count})",
   .expected_query_result = json::parse(
      R"([{"count": 2, "col": "B"},
          {"count": 3, "col": "A"}])"
   ),
};

const QueryTestScenario LIMIT_2_RANDOMIZE = {
   .name = "LIMIT_2_RANDOMIZE",
   .query = "data.project({key, col}).randomize(seed:=42).offset(2).limit(2).order(by:={col, key})",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "col": "A"},
          {"key": "id2", "col": "B"}])"
   ),
};

const QueryTestScenario LIMIT_3_RANDOMIZE = {
   .name = "LIMIT_3_RANDOMIZE",
   .query = "data.project({key, col}).randomize(seed:=42).offset(2).limit(3).order(by:={col, key})",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "col": "A"},
          {"key": "id2", "col": "B"},
          {"key": "id4", "col": "B"}])"
   ),
};

// The result of a randomize followed by a limit must be the prefix of the full randomized order for
// this seed (see RANDOMIZE_SEED: id3, id4, id1, ...).
const QueryTestScenario RANDOMIZE_WITH_LIMIT = {
   .name = "RANDOMIZE_WITH_LIMIT",
   .query = "data.project(key).randomize(seed:=1231).limit(3)",
   .expected_query_result = json::parse(
      R"([{"key": "id3"},
          {"key": "id4"},
          {"key": "id1"}])"
   ),
};

const QueryTestScenario AGGREGATE_LIMIT_RANDOMIZE = {
   .name = "AGGREGATE_LIMIT_RANDOMIZE",
   .query =
      "data.group(by:={key},aggs:={count:=count()}).randomize(seed:=12321).offset(1).limit(2)",
   .expected_query_result = json::parse(
      R"([{"count": 1, "key": "id4"},
          {"count": 1, "key": "id3"}])"
   ),
};

// Nothing above the randomize needs a column, so its input batches have no columns
const QueryTestScenario COUNT_AFTER_RANDOMIZE = {
   .name = "COUNT_AFTER_RANDOMIZE",
   .query = "data.randomize().group(by:={}, aggs:={count:=count()})",
   .expected_query_result = json::parse(R"([{"count": 5}])"),
};

const QueryTestScenario COUNT_AFTER_RANDOMIZE_SMALL_BATCHES = {
   .name = "COUNT_AFTER_RANDOMIZE_SMALL_BATCHES",
   .query = "data.randomize().group(by:={}, aggs:={count:=count()})",
   .expected_query_result = json::parse(R"([{"count": 5}])"),
   .query_options = rhydb::config::QueryOptions{.materialization_cutoff = 2},
};

// Without a seed, the start time of the query (in microseconds since the epoch) is the seed
constexpr int64_t START_TIME_1231 = 1231;

const QueryTestScenario UNSEEDED_USES_QUERY_START_TIME = {
   .name = "UNSEEDED_USES_QUERY_START_TIME",
   .query = "data.project(key).randomize()",
   .expected_query_result = json::parse(SEED_1231_ORDER),
   .start_time = START_TIME_1231,
};

const QueryTestScenario NULL_SEED_IS_UNSEEDED = {
   .name = "NULL_SEED_IS_UNSEEDED",
   .query = "data.project(key).randomize(seed:=null)",
   .expected_query_result = json::parse(SEED_1231_ORDER),
   .start_time = START_TIME_1231,
};

const QueryTestScenario STRING_SEED = {
   .name = "STRING_SEED",
   .query = "data.project(key).randomize(seed:='1231')",
   .expected_query_result = json::parse(SEED_1231_ORDER),
};

const QueryTestScenario POSITIONAL_SEED = {
   .name = "POSITIONAL_SEED",
   .query = "data.project(key).randomize(1231)",
   .expected_query_result = json::parse(SEED_1231_ORDER),
};

const QueryTestScenario NEGATIVE_SEED = {
   .name = "NEGATIVE_SEED",
   .query = "data.project(key).randomize(seed:=-5)",
   .expected_query_result = json::parse(
      R"([{"key": "id4"},
          {"key": "id5"},
          {"key": "id1"},
          {"key": "id3"},
          {"key": "id2"}])"
   ),
};

const QueryTestScenario SEED_BEYOND_UINT32 = {
   .name = "SEED_BEYOND_UINT32",
   .query = "data.project(key).randomize(seed:=5000000000)",
   .expected_query_result = json::parse(
      R"([{"key": "id1"},
          {"key": "id3"},
          {"key": "id2"},
          {"key": "id4"},
          {"key": "id5"}])"
   ),
};

const QueryTestScenario NON_NUMERIC_SEED = {
   .name = "NON_NUMERIC_SEED",
   .query = "data.project(key).randomize(seed:='abc')",
   .expected_error_message =
      "in randomize(...) at 1:19: coalesce() left argument: cannot cast 'abc' from STRING to INT64 "
      "at 1:19: Failed to parse string: 'abc' as a scalar of type int64",
};

const QueryTestScenario INPUT_WITH_HIDDEN_COLUMN = {
   .name = "INPUT_WITH_HIDDEN_COLUMN",
   .query = "data.map({__rhydb_randomize := 1}).randomize(seed:=1231)",
   .expected_error_message =
      "in randomize(...) at 1:36: withOrdinality() cannot add the column '__rhydb_randomize', the "
      "input already has a column with that name",
};

// Both calls use the start time of the query as their seed
const QueryTestScenario RANDOMIZE_TWICE_UNSEEDED = {
   .name = "RANDOMIZE_TWICE_UNSEEDED",
   .query = "data.project(key).randomize().randomize()",
   .expected_query_result = json::parse(
      R"([{"key": "id1"},
          {"key": "id5"},
          {"key": "id3"},
          {"key": "id2"},
          {"key": "id4"}])"
   ),
   .start_time = START_TIME_1231,
};

// A filter above a randomize keeps the relative order of the rows it keeps
const QueryTestScenario FILTER_AFTER_RANDOMIZE = {
   .name = "FILTER_AFTER_RANDOMIZE",
   .query = "data.project(key).randomize(seed:=1231).filter(key <> 'id4')",
   .expected_query_result = json::parse(
      R"([{"key": "id3"},
          {"key": "id1"},
          {"key": "id5"},
          {"key": "id2"}])"
   ),
};

}  // namespace

QUERY_TEST(
   RandomizeTest,
   TEST_DATA,
   ::testing::Values(
      RANDOMIZE_SEED,
      RANDOMIZE_INDEPENDENT_ON_COL_NUMS,
      RANDOMIZE_INDEPENDENT_ON_BATCH_SIZE,
      DIFFERENT_RANDOMIZE_SEED_DIFFERENT_RESULT,
      EXPLICIT_DO_NOT_RANDOMIZE,
      AGGREGATE_RANDOMIZE,
      ORDER_BY_PRECEDENCE,
      ORDER_BY_AGGREGATE_RANDOMIZE,
      LIMIT_2_RANDOMIZE,
      LIMIT_3_RANDOMIZE,
      RANDOMIZE_WITH_LIMIT,
      AGGREGATE_LIMIT_RANDOMIZE,
      COUNT_AFTER_RANDOMIZE,
      COUNT_AFTER_RANDOMIZE_SMALL_BATCHES,
      UNSEEDED_USES_QUERY_START_TIME,
      NULL_SEED_IS_UNSEEDED,
      STRING_SEED,
      POSITIONAL_SEED,
      NEGATIVE_SEED,
      SEED_BEYOND_UINT32,
      NON_NUMERIC_SEED,
      INPUT_WITH_HIDDEN_COLUMN,
      RANDOMIZE_TWICE_UNSEEDED,
      FILTER_AFTER_RANDOMIZE
   )
);
