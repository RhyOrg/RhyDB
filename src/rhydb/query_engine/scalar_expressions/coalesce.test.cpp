#include <string>
#include <vector>

#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

// Every type has a column `x_a` and a column `x_b`. The rows hold both values (id_0), only the
// `b` value (id_1), only the `a` value (id_2) and none (id_3).
const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"str_a", "a0"},
      {"str_b", "b0"},
      {"int_a", 1},
      {"int_b", 2},
      {"long_a", 10},
      {"long_b", 20},
      {"float_a", 1.5},
      {"float_b", 2.5},
      {"date_a", "2024-01-01"},
      {"date_b", "2024-02-02"},
      {"bool_a", false},
      {"bool_b", true},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"str_a", nullptr},
      {"str_b", "b1"},
      {"int_a", nullptr},
      {"int_b", 3},
      {"long_a", nullptr},
      {"long_b", 30},
      {"float_a", nullptr},
      {"float_b", 3.5},
      {"date_a", nullptr},
      {"date_b", "2024-03-03"},
      {"bool_a", nullptr},
      {"bool_b", true},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_2"},
      {"str_a", "a2"},
      {"str_b", nullptr},
      {"int_a", 5},
      {"int_b", nullptr},
      {"long_a", 50},
      {"long_b", nullptr},
      {"float_a", 5.5},
      {"float_b", nullptr},
      {"date_a", "2024-05-05"},
      {"date_b", nullptr},
      {"bool_a", true},
      {"bool_b", nullptr},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_3"},
      {"str_a", nullptr},
      {"str_b", nullptr},
      {"int_a", nullptr},
      {"int_b", nullptr},
      {"long_a", nullptr},
      {"long_b", nullptr},
      {"float_a", nullptr},
      {"float_b", nullptr},
      {"date_a", nullptr},
      {"date_b", nullptr},
      {"bool_a", nullptr},
      {"bool_b", nullptr},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "coalesce test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "str_a"
      type: "string"
    - name: "str_b"
      type: "string"
      generateIndex: true
    - name: "int_a"
      type: "int32"
    - name: "int_b"
      type: "int32"
    - name: "long_a"
      type: "int64"
    - name: "long_b"
      type: "int64"
    - name: "float_a"
      type: "float"
    - name: "float_b"
      type: "float"
    - name: "date_a"
      type: "date"
    - name: "date_b"
      type: "date"
    - name: "bool_a"
      type: "boolean"
    - name: "bool_b"
      type: "boolean"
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
   .without_unaligned_sequences = true,
};

nlohmann::json results(
   const nlohmann::json& id_0,
   const nlohmann::json& id_1,
   const nlohmann::json& id_2,
   const nlohmann::json& id_3
) {
   return nlohmann::json({
      {{"primaryKey", "id_0"}, {"r", id_0}},
      {{"primaryKey", "id_1"}, {"r", id_1}},
      {{"primaryKey", "id_2"}, {"r", id_2}},
      {{"primaryKey", "id_3"}, {"r", id_3}},
   });
}

// ---- one scenario per type ----

const QueryTestScenario STRING_SCENARIO = {
   .name = "STRING",
   .query = "data.map({r := str_a.coalesce(str_b)}).project({primaryKey, r})",
   .expected_query_result = results("a0", "b1", "a2", nullptr),
};

const QueryTestScenario DICTIONARY_ENCODED_STRING_ON_LEFT_SCENARIO = {
   .name = "DICTIONARY_ENCODED_STRING_ON_LEFT",
   .query = "data.map({r := str_b.coalesce(str_a)}).project({primaryKey, r})",
   .expected_query_result = results("b0", "b1", "a2", nullptr),
};

const QueryTestScenario INT32_SCENARIO = {
   .name = "INT32",
   .query = "data.map({r := int_a.coalesce(int_b)}).project({primaryKey, r})",
   .expected_query_result = results(1, 3, 5, nullptr),
};

const QueryTestScenario INT64_SCENARIO = {
   .name = "INT64",
   .query = "data.map({r := long_a.coalesce(long_b)}).project({primaryKey, r})",
   .expected_query_result = results(10, 30, 50, nullptr),
};

const QueryTestScenario FLOAT_SCENARIO = {
   .name = "FLOAT",
   .query = "data.map({r := float_a.coalesce(float_b)}).project({primaryKey, r})",
   .expected_query_result = results(1.5, 3.5, 5.5, nullptr),
};

const QueryTestScenario DATE_SCENARIO = {
   .name = "DATE",
   .query = "data.map({r := date_a.coalesce(date_b)}).project({primaryKey, r})",
   .expected_query_result = results("2024-01-01", "2024-03-03", "2024-05-05", nullptr),
};

// A `false` on the left is a value, not a null
const QueryTestScenario BOOLEAN_SCENARIO = {
   .name = "BOOLEAN",
   .query = "data.map({r := bool_a.coalesce(bool_b)}).project({primaryKey, r})",
   .expected_query_result = results(false, true, true, nullptr),
};

// Binary values are output base64 encoded
const QueryTestScenario BINARY_SCENARIO = {
   .name = "BINARY",
   .query = "data.map({r := coalesce(str_a::binary, str_b::binary)}).project({primaryKey, r})",
   .expected_query_result = results("YTA=", "YjE=", "YTI=", nullptr),
};

// ---- literals ----

const QueryTestScenario STRING_LITERAL_ON_RIGHT_SCENARIO = {
   .name = "STRING_LITERAL_ON_RIGHT",
   .query = "data.map({r := str_a.coalesce('none')}).project({primaryKey, r})",
   .expected_query_result = results("a0", "none", "a2", "none"),
};

const QueryTestScenario INT_LITERAL_ADAPTS_TO_INT32_SCENARIO = {
   .name = "INT_LITERAL_ADAPTS_TO_INT32",
   .query = "data.map({r := int_a.coalesce(0)}).project({primaryKey, r})",
   .expected_query_result = results(1, 0, 5, 0),
};

const QueryTestScenario INT_LITERAL_ADAPTS_TO_FLOAT_SCENARIO = {
   .name = "INT_LITERAL_ADAPTS_TO_FLOAT",
   .query = "data.map({r := float_a.coalesce(0)}).project({primaryKey, r})",
   .expected_query_result = results(1.5, 0.0, 5.5, 0.0),
};

const QueryTestScenario INT_LITERAL_ON_INT64_SCENARIO = {
   .name = "INT_LITERAL_ON_INT64",
   .query = "data.map({r := long_a.coalesce(7)}).project({primaryKey, r})",
   .expected_query_result = results(10, 7, 50, 7),
};

const QueryTestScenario INT_LITERAL_ON_LEFT_SCENARIO = {
   .name = "INT_LITERAL_ON_LEFT",
   .query = "data.map({r := coalesce(5, int_a)}).project({primaryKey, r})",
   .expected_query_result = results(5, 5, 5, 5),
};

const QueryTestScenario BOOLEAN_LITERAL_ON_RIGHT_SCENARIO = {
   .name = "BOOLEAN_LITERAL_ON_RIGHT",
   .query = "data.map({r := bool_a.coalesce(false)}).project({primaryKey, r})",
   .expected_query_result = results(false, false, true, false),
};

// ---- null arguments ----

const QueryTestScenario BARE_NULL_ON_RIGHT_SCENARIO = {
   .name = "BARE_NULL_ON_RIGHT",
   .query = "data.map({r := str_a.coalesce(null)}).project({primaryKey, r})",
   .expected_query_result = results("a0", nullptr, "a2", nullptr),
};

const QueryTestScenario BARE_NULL_ON_LEFT_SCENARIO = {
   .name = "BARE_NULL_ON_LEFT",
   .query = "data.map({r := coalesce(null, int_b)}).project({primaryKey, r})",
   .expected_query_result = results(2, 3, nullptr, nullptr),
};

const QueryTestScenario TYPED_NULL_ON_LEFT_SCENARIO = {
   .name = "TYPED_NULL_ON_LEFT",
   .query = "data.map({r := coalesce(null::int32, 4)}).project({primaryKey, r})",
   .expected_query_result = results(4, 4, 4, 4),
};

const QueryTestScenario BOTH_BARE_NULL_SCENARIO = {
   .name = "BOTH_BARE_NULL",
   .query = "data.map({r := coalesce(null, null)}).project({primaryKey, r})",
   .expected_error_message = "coalesce(): at least one argument must have a type, e.g. null::int32",
};

// ---- composition ----

const QueryTestScenario NESTED_METHOD_SYNTAX_SCENARIO = {
   .name = "NESTED_METHOD_SYNTAX",
   .query = "data.map({r := str_a.coalesce(str_b).coalesce('none')}).project({primaryKey, r})",
   .expected_query_result = results("a0", "b1", "a2", "none"),
};

const QueryTestScenario NESTED_FUNCTION_SYNTAX_SCENARIO = {
   .name = "NESTED_FUNCTION_SYNTAX",
   .query = "data.map({r := coalesce(str_b, coalesce(str_a, 'none'))}).project({primaryKey, r})",
   .expected_query_result = results("b0", "b1", "a2", "none"),
};

const QueryTestScenario FILTER_AFTER_MAP_SCENARIO = {
   .name = "FILTER_AFTER_MAP",
   .query = "data.map({r := int_a.coalesce(int_b)}).filter(r > 2).project({primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_1"}},
      {{"primaryKey", "id_2"}},
   }),
};

const QueryTestScenario ON_MAPPED_COLUMN_SCENARIO = {
   .name = "ON_MAPPED_COLUMN",
   .query =
      "data.map({x := str_a}).map({r := x.coalesce(str_b)}).limit(10).project({primaryKey, r})",
   .expected_query_result = results("a0", "b1", "a2", nullptr),
};

// ---- filter on a table scan ----

const QueryTestScenario FILTER_IN_TABLE_SCAN_THROWS_SCENARIO = {
   .name = "FILTER_IN_TABLE_SCAN_THROWS",
   .query = "data.filter(bool_a.coalesce(false)).project({primaryKey})",
   .expected_error_message =
      "A coalesce() cannot be evaluated in a filter on a table scan. Compute the value with map() "
      "first, e.g. data.map({x := a.coalesce(0)}).filter(x > 3)",
};

}  // namespace

QUERY_TEST(
   Coalesce,
   TEST_DATA,
   ::testing::Values(
      STRING_SCENARIO,
      DICTIONARY_ENCODED_STRING_ON_LEFT_SCENARIO,
      INT32_SCENARIO,
      INT64_SCENARIO,
      FLOAT_SCENARIO,
      DATE_SCENARIO,
      BOOLEAN_SCENARIO,
      BINARY_SCENARIO,
      STRING_LITERAL_ON_RIGHT_SCENARIO,
      INT_LITERAL_ADAPTS_TO_INT32_SCENARIO,
      INT_LITERAL_ADAPTS_TO_FLOAT_SCENARIO,
      INT_LITERAL_ON_INT64_SCENARIO,
      INT_LITERAL_ON_LEFT_SCENARIO,
      BOOLEAN_LITERAL_ON_RIGHT_SCENARIO,
      BARE_NULL_ON_RIGHT_SCENARIO,
      BARE_NULL_ON_LEFT_SCENARIO,
      TYPED_NULL_ON_LEFT_SCENARIO,
      BOTH_BARE_NULL_SCENARIO,
      NESTED_METHOD_SYNTAX_SCENARIO,
      NESTED_FUNCTION_SYNTAX_SCENARIO,
      FILTER_AFTER_MAP_SCENARIO,
      ON_MAPPED_COLUMN_SCENARIO,
      FILTER_IN_TABLE_SCAN_THROWS_SCENARIO
   )
);
