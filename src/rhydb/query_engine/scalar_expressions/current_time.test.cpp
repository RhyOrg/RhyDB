#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rhydb/common/timestamp.h"
#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::common::Timestamp;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "currentTime test"
  metadata:
    - name: "primaryKey"
      type: "string"
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "A"}},
   {{"gene1", "*"}},
};

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
   .without_unaligned_sequences = true,
};

// 2026-12-16T09:03:15.123456Z
constexpr Timestamp START_TIME = 1'797'411'795'123'456;

const QueryTestScenario RETURNS_THE_START_TIME_SCENARIO = {
   .name = "RETURNS_THE_START_TIME",
   .query = "table({{t := currentTime()}})",
   .expected_query_result = nlohmann::json({{{"t", "2026-12-16T09:03:15.123456Z"}}}),
   .start_time = START_TIME,
};

const QueryTestScenario SAME_VALUE_IN_EVERY_ROW_SCENARIO = {
   .name = "SAME_VALUE_IN_EVERY_ROW",
   .query = "data.map({t := currentTime()}).project({primaryKey, t}).order(by:={primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"t", "2026-12-16T09:03:15.123456Z"}},
      {{"primaryKey", "id_1"}, {"t", "2026-12-16T09:03:15.123456Z"}},
   }),
   .start_time = START_TIME,
};

const QueryTestScenario CAST_TO_INT64_SCENARIO = {
   .name = "CAST_TO_INT64",
   .query = "table({{n := currentTime()::int64}})",
   .expected_query_result = nlohmann::json({{{"n", START_TIME}}}),
   .start_time = START_TIME,
};

const QueryTestScenario FILTER_ABOVE_MAP_SCENARIO = {
   .name = "FILTER_ABOVE_MAP",
   .query =
      "data.map({t := currentTime()})"
      ".filter(t = '2026-12-16T09:03:15.123456Z'::timestamp).project({primaryKey})"
      ".order(by:={primaryKey})",
   .expected_query_result = nlohmann::json({{{"primaryKey", "id_0"}}, {{"primaryKey", "id_1"}}}),
   .start_time = START_TIME,
};

// The following scenarios use the real clock: all calls of one query return the same value, even
// if the clock advances in between.

const QueryTestScenario ALL_CALLS_RETURN_THE_SAME_VALUE_SCENARIO = {
   .name = "ALL_CALLS_RETURN_THE_SAME_VALUE",
   .query =
      "table({{a := currentTime(), b := currentTime()}}).map({id := 1}).filter(a = b)"
      ".group(by:={}, aggs:={n := count()})",
   .expected_query_result = nlohmann::json({{{"n", 1}}}),
};

const QueryTestScenario SUBQUERY_SEES_THE_SAME_VALUE_SCENARIO = {
   .name = "SUBQUERY_SEES_THE_SAME_VALUE",
   .query =
      "table({{t := currentTime()}}).filter(t.in(table({{t := currentTime()}}).project({t})))"
      ".group(by:={}, aggs:={n := count()})",
   .expected_query_result = nlohmann::json({{{"n", 1}}}),
};

const QueryTestScenario ARGUMENT_THROWS_SCENARIO = {
   .name = "ARGUMENT_THROWS",
   .query = "table({{t := currentTime(1)}})",
   .expected_error_message = "currentTime() received too many positional arguments",
};

const QueryTestScenario METHOD_CALL_SYNTAX_THROWS_SCENARIO = {
   .name = "METHOD_CALL_SYNTAX_THROWS",
   .query = "data.map({t := primaryKey.currentTime()})",
   .expected_error_message = "currentTime() received too many positional arguments",
};

}  // namespace

QUERY_TEST(
   CurrentTimeTest,
   TEST_DATA,
   ::testing::Values(
      RETURNS_THE_START_TIME_SCENARIO,
      SAME_VALUE_IN_EVERY_ROW_SCENARIO,
      CAST_TO_INT64_SCENARIO,
      FILTER_ABOVE_MAP_SCENARIO,
      ALL_CALLS_RETURN_THE_SAME_VALUE_SCENARIO,
      SUBQUERY_SEES_THE_SAME_VALUE_SCENARIO,
      ARGUMENT_THROWS_SCENARIO,
      METHOD_CALL_SYNTAX_THROWS_SCENARIO
   )
);
