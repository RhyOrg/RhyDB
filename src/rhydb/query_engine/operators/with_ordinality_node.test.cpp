#include <vector>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using nlohmann::json;

using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const auto DATA_JSON = R"(
[
  {"key": "id1", "col": "A", "segment1": null, "unaligned_segment1": null, "gene1": null},
  {"key": "id2", "col": "B", "segment1": null, "unaligned_segment1": null, "gene1": null},
  {"key": "id3", "col": "A", "segment1": null, "unaligned_segment1": null, "gene1": null},
  {"key": "id4", "col": "B", "segment1": null, "unaligned_segment1": null, "gene1": null},
  {"key": "id5", "col": "A", "segment1": null, "unaligned_segment1": null, "gene1": null}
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

// A plain scan is in storage order, so the ordinals are a stable 1..n in that order.
const QueryTestScenario PLAIN = {
   .name = "WITH_ORDINALITY_PLAIN",
   .query = "data.project(key).withOrdinality()",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "ordinality": 1},
          {"key": "id2", "ordinality": 2},
          {"key": "id3", "ordinality": 3},
          {"key": "id4", "ordinality": 4},
          {"key": "id5", "ordinality": 5}])"
   ),
};

// The numbering counts the rows that survive the filter, densely and without gaps.
const QueryTestScenario AFTER_FILTER = {
   .name = "WITH_ORDINALITY_AFTER_FILTER",
   .query = "data.filter(col='A').project(key).withOrdinality()",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "ordinality": 1},
          {"key": "id3", "ordinality": 2},
          {"key": "id5", "ordinality": 3}])"
   ),
};

// Numbering follows the order established by a preceding order().
const QueryTestScenario AFTER_ORDER = {
   .name = "WITH_ORDINALITY_AFTER_ORDER",
   .query = "data.project(key).order(by:={key.desc()}).withOrdinality()",
   .expected_query_result = json::parse(
      R"([{"key": "id5", "ordinality": 1},
          {"key": "id4", "ordinality": 2},
          {"key": "id3", "ordinality": 3},
          {"key": "id2", "ordinality": 4},
          {"key": "id1", "ordinality": 5}])"
   ),
};

// A limit after the numbering keeps the ordinals of the retained rows.
const QueryTestScenario AFTER_LIMIT = {
   .name = "WITH_ORDINALITY_AFTER_LIMIT",
   .query = "data.project(key).withOrdinality().limit(2)",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "ordinality": 1},
          {"key": "id2", "ordinality": 2}])"
   ),
};

// An offset after the numbering drops the leading rows but keeps the surviving ordinals.
const QueryTestScenario AFTER_OFFSET = {
   .name = "WITH_ORDINALITY_AFTER_OFFSET",
   .query = "data.project(key).withOrdinality().offset(2)",
   .expected_query_result = json::parse(
      R"([{"key": "id3", "ordinality": 3},
          {"key": "id4", "ordinality": 4},
          {"key": "id5", "ordinality": 5}])"
   ),
};

// order().withOrdinality().limit(k) without an offset: the SelectKRewritePass pushes the prefix
// limit below the numbering (and combines it with the order into a top-k). The result must be
// unchanged - the first k rows in order, numbered 1..k.
const QueryTestScenario PREFIX_LIMIT_AFTER_ORDER = {
   .name = "WITH_ORDINALITY_PREFIX_LIMIT_AFTER_ORDER",
   .query = "data.project(key).order(by:={key.desc()}).withOrdinality().limit(2)",
   .expected_query_result = json::parse(
      R"([{"key": "id5", "ordinality": 1},
          {"key": "id4", "ordinality": 2}])"
   ),
};

// order().withOrdinality().offset(n).limit(k): the offset blocks the prefix pushdown, so the rows
// are numbered over the full ordered input and the window keeps their original ordinals.
const QueryTestScenario WINDOW_AFTER_ORDER = {
   .name = "WITH_ORDINALITY_WINDOW_AFTER_ORDER",
   .query = "data.project(key).order(by:={key.desc()}).withOrdinality().offset(1).limit(2)",
   .expected_query_result = json::parse(
      R"([{"key": "id4", "ordinality": 2},
          {"key": "id3", "ordinality": 3}])"
   ),
};

// The ordinal column can be referenced by subsequent operators. A filter on it does not renumber.
const QueryTestScenario FILTER_ON_ORDINAL = {
   .name = "WITH_ORDINALITY_FILTER_ON_ORDINAL",
   .query = "data.project(key).withOrdinality().filter(ordinality > 3)",
   .expected_query_result = json::parse(
      R"([{"key": "id4", "ordinality": 4},
          {"key": "id5", "ordinality": 5}])"
   ),
};

// Projecting only the ordinal leaves the child with no required columns, so the child emits
// zero-column batches; the row count must still drive the numbering.
const QueryTestScenario PROJECT_ONLY_ORDINAL = {
   .name = "WITH_ORDINALITY_PROJECT_ONLY_ORDINAL",
   .query = "data.withOrdinality().project(ordinality)",
   .expected_query_result = json::parse(
      R"([{"ordinality": 1},
          {"ordinality": 2},
          {"ordinality": 3},
          {"ordinality": 4},
          {"ordinality": 5}])"
   ),
};

const QueryTestScenario CUSTOM_NAME = {
   .name = "WITH_ORDINALITY_CUSTOM_NAME",
   .query = "data.filter(col='A').project(key).withOrdinality(as:=row_number)",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "row_number": 1},
          {"key": "id3", "row_number": 2},
          {"key": "id5", "row_number": 3}])"
   ),
};

// Two uses with different names are allowed; the second numbers the rows again at its position.
const QueryTestScenario TWO_USES = {
   .name = "WITH_ORDINALITY_TWO_USES",
   .query =
      "data.project(key).withOrdinality(as:=first).filter(first > 2).withOrdinality(as:=second)",
   .expected_query_result = json::parse(
      R"([{"key": "id3", "first": 3, "second": 1},
          {"key": "id4", "first": 4, "second": 2},
          {"key": "id5", "first": 5, "second": 3}])"
   ),
};

const QueryTestScenario EMPTY_INPUT = {
   .name = "WITH_ORDINALITY_EMPTY_INPUT",
   .query = "data.filter(col='does_not_exist').project(key).withOrdinality()",
   .expected_query_result = json::array(),
};

// The numbering is independent of batch size: forcing many small batches gives the same ordinals.
const QueryTestScenario MULTI_BATCH = {
   .name = "WITH_ORDINALITY_MULTI_BATCH",
   .query = "data.project(key).withOrdinality()",
   .expected_query_result = json::parse(
      R"([{"key": "id1", "ordinality": 1},
          {"key": "id2", "ordinality": 2},
          {"key": "id3", "ordinality": 3},
          {"key": "id4", "ordinality": 4},
          {"key": "id5", "ordinality": 5}])"
   ),
   .query_options = rhydb::config::QueryOptions{.materialization_cutoff = 2},
};

// An aggregation produces an unordered result, so which group gets which ordinal is arbitrary.
// We only assert that the ordinals are a dense 1..n set by ordering on them and keeping the count.
const QueryTestScenario AFTER_GROUP = {
   .name = "WITH_ORDINALITY_AFTER_GROUP",
   .query =
      "data.group(by:={col},aggs:={count:=count()}).withOrdinality().order(by:={ordinality})."
      "project(ordinality)",
   .expected_query_result = json::parse(
      R"([{"ordinality": 1},
          {"ordinality": 2}])"
   ),
};

// Enough rows that, with small batches, the filtered scan reaches withOrdinality in many batches.
// The numbering must continue across them in storage order, and the ordinals must stay attached to
// their rows when a later order reverses them.
constexpr int MANY_ROWS_COUNT = 200;

std::string manyRowsKey(int index) {
   return fmt::format("id{:03}", index);
}

const QueryTestData MANY_ROWS_TEST_DATA{
   .ndjson_input_data =
      [] {
         std::vector<json> rows;
         rows.reserve(MANY_ROWS_COUNT);
         for (int i = 0; i < MANY_ROWS_COUNT; ++i) {
            rows.push_back({
               {"key", manyRowsKey(i)},
               {"col", i % 2 == 0 ? "A" : "B"},
               {"segment1", nullptr},
               {"unaligned_segment1", nullptr},
               {"gene1", nullptr},
            });
         }
         return rows;
      }(),
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
};

const QueryTestScenario REORDERED_MULTI_BATCH = {
   .name = "WITH_ORDINALITY_REORDERED_MULTI_BATCH",
   .query =
      "data.filter(col='A').withOrdinality().order(by:={key.desc()}).project({key, ordinality})",
   .expected_query_result =
      [] {
         auto expected = json::array();
         for (int i = MANY_ROWS_COUNT - 2; i >= 0; i -= 2) {
            expected.push_back({{"key", manyRowsKey(i)}, {"ordinality", (i / 2) + 1}});
         }
         return expected;
      }(),
   .query_options = rhydb::config::QueryOptions{.materialization_cutoff = 4},
};

}  // namespace

QUERY_TEST(
   WithOrdinalityTest,
   TEST_DATA,
   ::testing::Values(
      PLAIN,
      AFTER_FILTER,
      AFTER_ORDER,
      AFTER_LIMIT,
      AFTER_OFFSET,
      PREFIX_LIMIT_AFTER_ORDER,
      WINDOW_AFTER_ORDER,
      FILTER_ON_ORDINAL,
      PROJECT_ONLY_ORDINAL,
      CUSTOM_NAME,
      TWO_USES,
      EMPTY_INPUT,
      MULTI_BATCH,
      AFTER_GROUP
   )
);

QUERY_TEST(
   WithOrdinalityManyRowsTest,
   MANY_ROWS_TEST_DATA,
   ::testing::Values(REORDERED_MULTI_BATCH)
);
