#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"country", "CH"},
      {"timestamp_str", "2026-12-16T09:03:15Z"},
      {"region", "Europe"},
      {"segment1", nullptr},
      {"unaligned_segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"country", "DE"},
      {"timestamp_str", "2026-12-16T10:03:15+01:00"},
      {"region", "Europe"},
      {"segment1", nullptr},
      {"unaligned_segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_2"},
      {"country", "CH"},
      {"timestamp_str", nullptr},
      {"region", "Europe"},
      {"segment1", nullptr},
      {"unaligned_segment1", nullptr},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "timestamp test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "country"
      type: "string"
    - name: "timestamp_str"
      type: "string"
    - name: "region"
      type: "string"
      generateIndex: true
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "ACGT"}},
   {{"gene1", "*"}},
};

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
};

// Three rows with increasing timestamps and one null
const std::string TIMESTAMP_TABLE =
   "table({{id := 1, t := '2026-12-16T09:03:15.123456Z'::timestamp},"
   "{2, '2026-12-17T00:00:00Z'::timestamp},"
   "{3, '2025-01-01T00:00:00Z'::timestamp},"
   "{4, null}})";

// ---- literals and output ----

const QueryTestScenario OUTPUT_IS_ISO_8601_IN_UTC_SCENARIO = {
   .name = "OUTPUT_IS_ISO_8601_IN_UTC",
   .query =
      "table({{t := '2026-12-16T09:03:15.123456Z'::timestamp},{'1970-01-01T00:00:00Z'::"
      "timestamp}})",
   .expected_query_result = nlohmann::json({
      {{"t", "2026-12-16T09:03:15.123456Z"}},
      {{"t", "1970-01-01T00:00:00.000000Z"}},
   }),
};

const QueryTestScenario NULL_TIMESTAMP_SCENARIO = {
   .name = "NULL_TIMESTAMP",
   .query = "table({{t := null::timestamp},{'2026-12-16T09:03:15Z'::timestamp}})",
   .expected_query_result = nlohmann::json({
      {{"t", nullptr}},
      {{"t", "2026-12-16T09:03:15.000000Z"}},
   }),
};

const QueryTestScenario TIMESTAMP_COLUMN_IN_MAP_SCENARIO = {
   .name = "TIMESTAMP_COLUMN_IN_MAP",
   .query = "data.map({t := '2026-12-16T09:03:15Z'::timestamp}).project({primaryKey, t}).limit(1)",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"t", "2026-12-16T09:03:15.000000Z"}},
   }),
};

// ---- comparisons ----

const QueryTestScenario COMPARISON_AFTER_TABLE_SCENARIO = {
   .name = "COMPARISON_AFTER_TABLE",
   .query = TIMESTAMP_TABLE + ".filter(t > '2026-12-16T12:00:00Z'::timestamp).project({id})",
   .expected_query_result = nlohmann::json({{{"id", 2}}}),
};

const QueryTestScenario EQUALITY_SCENARIO = {
   .name = "EQUALITY",
   .query = TIMESTAMP_TABLE + ".filter(t = '2026-12-16T09:03:15.123456Z'::timestamp).project({id})",
   .expected_query_result = nlohmann::json({{{"id", 1}}}),
};

const QueryTestScenario EQUALITY_IGNORES_THE_NOTATION_SCENARIO = {
   .name = "EQUALITY_IGNORES_THE_NOTATION",
   .query = TIMESTAMP_TABLE +
            ".filter(t = '2026-12-16T10:03:15.123456+01:00'::timestamp)"
            ".project({id})",
   .expected_query_result = nlohmann::json({{{"id", 1}}}),
};

const QueryTestScenario NOT_EQUALS_EXCLUDES_NULL_SCENARIO = {
   .name = "NOT_EQUALS_EXCLUDES_NULL",
   .query = TIMESTAMP_TABLE +
            ".filter(t <> '2026-12-17T00:00:00Z'::timestamp).project({id})"
            ".order(by:={id})",
   .expected_query_result = nlohmann::json({{{"id", 1}}, {{"id", 3}}}),
};

const QueryTestScenario COMPARISON_OF_TWO_COLUMNS_SCENARIO = {
   .name = "COMPARISON_OF_TWO_COLUMNS",
   .query =
      "table({{a := '2026-12-16T09:03:15Z'::timestamp, b := '2026-12-17T00:00:00Z'::"
      "timestamp},{'2026-12-18T00:00:00Z'::timestamp, '2026-12-17T00:00:00Z'::timestamp}})"
      ".map({id := 1}).filter(a < b).project({a})",
   .expected_query_result = nlohmann::json({{{"a", "2026-12-16T09:03:15.000000Z"}}}),
};

const QueryTestScenario FILTER_ON_MAPPED_TIMESTAMP_SCENARIO = {
   .name = "FILTER_ON_MAPPED_TIMESTAMP",
   .query =
      "data.map({t := '2026-12-16T09:03:15Z'::timestamp})"
      ".filter(t >= '2026-12-16T09:03:15Z'::timestamp).project({primaryKey})"
      ".order(by:={primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}},
      {{"primaryKey", "id_1"}},
      {{"primaryKey", "id_2"}},
   }),
};

const QueryTestScenario FILTER_ON_MAPPED_TIMESTAMP_MATCHING_NOTHING_SCENARIO = {
   .name = "FILTER_ON_MAPPED_TIMESTAMP_MATCHING_NOTHING",
   .query =
      "data.map({t := '2026-12-16T09:03:15Z'::timestamp})"
      ".filter(t > '2026-12-16T09:03:15Z'::timestamp).project({primaryKey})",
   .expected_query_result = nlohmann::json::array(),
};

const QueryTestScenario COMPARE_TIMESTAMP_WITH_DATE_THROWS_SCENARIO = {
   .name = "COMPARE_TIMESTAMP_WITH_DATE_THROWS",
   .query = TIMESTAMP_TABLE + ".filter(t > '2026-12-16'::date)",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got TIMESTAMP and DATE32; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario COMPARE_TIMESTAMP_WITH_STRING_THROWS_SCENARIO = {
   .name = "COMPARE_TIMESTAMP_WITH_STRING_THROWS",
   .query = TIMESTAMP_TABLE + ".filter('2026-12-16T09:03:15Z' = t)",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got STRING and TIMESTAMP; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario IS_SCENARIO = {
   .name = "IS",
   .query = TIMESTAMP_TABLE + ".filter(t.is('2026-12-17T00:00:00Z'::timestamp)).project({id})",
   .expected_query_result = nlohmann::json({{{"id", 2}}}),
};

const QueryTestScenario IS_NULL_SCENARIO = {
   .name = "IS_NULL",
   .query = TIMESTAMP_TABLE + ".filter(t.is(null)).project({id})",
   .expected_query_result = nlohmann::json({{{"id", 4}}}),
};

const QueryTestScenario IS_WITH_DATE_THROWS_SCENARIO = {
   .name = "IS_WITH_DATE_THROWS",
   .query = TIMESTAMP_TABLE + ".filter(t.is('2026-12-17'::date))",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got TIMESTAMP and DATE32; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario IN_WITH_STRING_THROWS_SCENARIO = {
   .name = "IN_WITH_STRING_THROWS",
   .query = TIMESTAMP_TABLE + ".filter(t.in({'2026-12-17T00:00:00Z'}))",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got TIMESTAMP and STRING; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario IN_WITH_TIMESTAMPS_SCENARIO = {
   .name = "IN_WITH_TIMESTAMPS",
   .query =
      TIMESTAMP_TABLE +
      ".filter(t.in({'2026-12-17T00:00:00Z'::timestamp, '2025-01-01T01:00:00+01:00'::timestamp}))"
      ".project({id}).order(by:={id})",
   .expected_query_result = nlohmann::json({{{"id", 2}}, {{"id", 3}}}),
};

const QueryTestScenario IN_SUBQUERY_SCENARIO = {
   .name = "IN_SUBQUERY",
   .query = TIMESTAMP_TABLE + ".filter(t.in(" + TIMESTAMP_TABLE +
            ".filter(id >= 2).project({t}))).project({id}).order(by:={id})",
   // The subquery's null (id 4) matches nothing
   .expected_query_result = nlohmann::json({{{"id", 2}}, {{"id", 3}}}),
};

const QueryTestScenario BETWEEN_SCENARIO = {
   .name = "BETWEEN",
   .query = TIMESTAMP_TABLE +
            ".filter(t.between('2026-12-16T09:03:15.123456Z'::timestamp, "
            "'2026-12-17T00:00:00Z'::timestamp)).project({id}).order(by:={id})",
   // Both bounds are inclusive
   .expected_query_result = nlohmann::json({{{"id", 1}}, {{"id", 2}}}),
};

const QueryTestScenario BETWEEN_WITH_OPEN_LOWER_BOUND_SCENARIO = {
   .name = "BETWEEN_WITH_OPEN_LOWER_BOUND",
   .query = TIMESTAMP_TABLE +
            ".filter(t.between(null, '2026-12-16T09:03:15.123456Z'::timestamp))"
            ".project({id}).order(by:={id})",
   .expected_query_result = nlohmann::json({{{"id", 1}}, {{"id", 3}}}),
};

const QueryTestScenario BETWEEN_WITH_OPEN_UPPER_BOUND_SCENARIO = {
   .name = "BETWEEN_WITH_OPEN_UPPER_BOUND",
   .query = TIMESTAMP_TABLE +
            ".filter(t.between('2026-12-16T09:03:15.123457Z'::timestamp, null))"
            ".project({id})",
   .expected_query_result = nlohmann::json({{{"id", 2}}}),
};

const QueryTestScenario BETWEEN_IN_MAP_SCENARIO = {
   .name = "BETWEEN_IN_MAP",
   .query = TIMESTAMP_TABLE +
            ".map({b := t.between('2026-01-01T00:00:00Z'::timestamp, null)})"
            ".project({id, b}).order(by:={id})",
   .expected_query_result = nlohmann::json({
      {{"id", 1}, {"b", true}},
      {{"id", 2}, {"b", true}},
      {{"id", 3}, {"b", false}},
      {{"id", 4}, {"b", nullptr}},
   }),
};

const QueryTestScenario BETWEEN_WITH_DATES_THROWS_SCENARIO = {
   .name = "BETWEEN_WITH_DATES_THROWS",
   .query = TIMESTAMP_TABLE + ".filter(t.between('2026-12-16'::date, '2026-12-17'::date))",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got TIMESTAMP and DATE32; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario BETWEEN_WITH_INTEGERS_THROWS_SCENARIO = {
   .name = "BETWEEN_WITH_INTEGERS_THROWS",
   .query = TIMESTAMP_TABLE + ".filter(t.between(1, null))",
   .expected_error_message =
      "a timestamp can only be compared with a timestamp, but got TIMESTAMP and INT64; cast the "
      "other side with e.g. '2026-12-16T09:03:15Z'::timestamp",
};

const QueryTestScenario SCHEMA_SCENARIO = {
   .name = "SCHEMA",
   .query = TIMESTAMP_TABLE + ".schema()",
   .expected_query_result = nlohmann::json({
      {{"fieldName", "id"}, {"type", "INT64"}},
      {{"fieldName", "t"}, {"type", "TIMESTAMP"}},
   }),
};

// ---- ordering and aggregation ----

const QueryTestScenario ORDER_ASCENDING_SCENARIO = {
   .name = "ORDER_ASCENDING",
   .query = TIMESTAMP_TABLE + ".order(by:={t.asc()}).project({id})",
   // Nulls come first in an ascending order
   .expected_query_result = nlohmann::json({{{"id", 4}}, {{"id", 3}}, {{"id", 1}}, {{"id", 2}}}),
};

const QueryTestScenario ORDER_DESCENDING_SCENARIO = {
   .name = "ORDER_DESCENDING",
   .query = TIMESTAMP_TABLE + ".order(by:={t.desc()}).project({id}).limit(2)",
   // Nulls come last in a descending order
   .expected_query_result = nlohmann::json({{{"id", 2}}, {{"id", 1}}}),
};

const QueryTestScenario MIN_AND_MAX_SCENARIO = {
   .name = "MIN_AND_MAX",
   .query = TIMESTAMP_TABLE +
            ".group(by:={}, aggs:={first := min(t), last := max(t), n := "
            "count(t)})",
   .expected_query_result = nlohmann::json({
      {
         {"first", "2025-01-01T00:00:00.000000Z"},
         {"last", "2026-12-17T00:00:00.000000Z"},
         {"n", 3},
      },
   }),
};

const QueryTestScenario GROUP_BY_TIMESTAMP_SCENARIO = {
   .name = "GROUP_BY_TIMESTAMP",
   .query =
      "table({{t := '2026-12-16T09:03:15Z'::timestamp},{'2026-12-16T09:03:15Z'::timestamp},"
      "{'2026-12-17T00:00:00Z'::timestamp},{null}})"
      ".group(by:={t}, aggs:={n := count()}).order(by:={t.asc()})",
   .expected_query_result = nlohmann::json({
      {{"t", nullptr}, {"n", 1}},
      {{"t", "2026-12-16T09:03:15.000000Z"}, {"n", 2}},
      {{"t", "2026-12-17T00:00:00.000000Z"}, {"n", 1}},
   }),
};

const QueryTestScenario GROUP_BY_MAPPED_TIMESTAMP_ON_TABLE_SCAN_SCENARIO = {
   .name = "GROUP_BY_MAPPED_TIMESTAMP_ON_TABLE_SCAN",
   .query =
      "data.map({t := '2026-12-16T09:03:15Z'::timestamp})"
      ".group(by:={t, country}, aggs:={n := count()}).order(by:={country.asc()})",
   .expected_query_result = nlohmann::json({
      {{"t", "2026-12-16T09:03:15.000000Z"}, {"country", "CH"}, {"n", 2}},
      {{"t", "2026-12-16T09:03:15.000000Z"}, {"country", "DE"}, {"n", 1}},
   }),
};

// The indexed `region` would let the bitmap aggregation take this grouping, but it has no
// timestamp support, so the generic aggregation must handle it
const QueryTestScenario GROUP_BY_TIMESTAMP_FROM_COLUMN_AND_INDEXED_COLUMN_SCENARIO = {
   .name = "GROUP_BY_TIMESTAMP_FROM_COLUMN_AND_INDEXED_COLUMN",
   .query =
      "data.map({t := timestamp_str::timestamp})"
      ".group(by:={t, region}, aggs:={n := count()}).order(by:={t})",
   .expected_query_result = nlohmann::json({
      {{"t", nullptr}, {"region", "Europe"}, {"n", 1}},
      {{"t", "2026-12-16T09:03:15.000000Z"}, {"region", "Europe"}, {"n", 2}},
   }),
};

const QueryTestScenario SUM_OF_TIMESTAMP_THROWS_SCENARIO = {
   .name = "SUM_OF_TIMESTAMP_THROWS",
   .query = TIMESTAMP_TABLE + ".group(by:={}, aggs:={s := sum(t)})",
   .expected_error_message =
      "aggregate 's': sum requires a numeric (int, int64 or float) column, but 't' has type "
      "TIMESTAMP",
};

const QueryTestScenario MIN_OF_UNORDERED_TYPE_THROWS_SCENARIO = {
   .name = "MIN_OF_UNORDERED_TYPE_THROWS",
   .query = "table({{b := 'a'::binary}}).group(by:={}, aggs:={m := min(b)})",
   .expected_error_message =
      "aggregate 'm': min requires a numeric, date, timestamp, string or boolean column, but 'b' "
      "has type BINARY",
};

}  // namespace

QUERY_TEST(
   TimestampTest,
   TEST_DATA,
   ::testing::Values(
      OUTPUT_IS_ISO_8601_IN_UTC_SCENARIO,
      NULL_TIMESTAMP_SCENARIO,
      TIMESTAMP_COLUMN_IN_MAP_SCENARIO,
      COMPARISON_AFTER_TABLE_SCENARIO,
      EQUALITY_SCENARIO,
      EQUALITY_IGNORES_THE_NOTATION_SCENARIO,
      NOT_EQUALS_EXCLUDES_NULL_SCENARIO,
      COMPARISON_OF_TWO_COLUMNS_SCENARIO,
      FILTER_ON_MAPPED_TIMESTAMP_SCENARIO,
      FILTER_ON_MAPPED_TIMESTAMP_MATCHING_NOTHING_SCENARIO,
      COMPARE_TIMESTAMP_WITH_DATE_THROWS_SCENARIO,
      COMPARE_TIMESTAMP_WITH_STRING_THROWS_SCENARIO,
      IS_SCENARIO,
      IS_NULL_SCENARIO,
      IS_WITH_DATE_THROWS_SCENARIO,
      IN_WITH_STRING_THROWS_SCENARIO,
      IN_WITH_TIMESTAMPS_SCENARIO,
      IN_SUBQUERY_SCENARIO,
      BETWEEN_SCENARIO,
      BETWEEN_WITH_OPEN_LOWER_BOUND_SCENARIO,
      BETWEEN_WITH_OPEN_UPPER_BOUND_SCENARIO,
      BETWEEN_IN_MAP_SCENARIO,
      BETWEEN_WITH_DATES_THROWS_SCENARIO,
      BETWEEN_WITH_INTEGERS_THROWS_SCENARIO,
      SCHEMA_SCENARIO,
      ORDER_ASCENDING_SCENARIO,
      ORDER_DESCENDING_SCENARIO,
      MIN_AND_MAX_SCENARIO,
      GROUP_BY_TIMESTAMP_SCENARIO,
      GROUP_BY_MAPPED_TIMESTAMP_ON_TABLE_SCAN_SCENARIO,
      GROUP_BY_TIMESTAMP_FROM_COLUMN_AND_INDEXED_COLUMN_SCENARIO,
      SUM_OF_TIMESTAMP_THROWS_SCENARIO,
      MIN_OF_UNORDERED_TYPE_THROWS_SCENARIO
   )
);
