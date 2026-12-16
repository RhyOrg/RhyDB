#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json createData(
   const std::string& primary_key,
   const nlohmann::json& int32_value,
   const nlohmann::json& int64_value
) {
   return {
      {"primaryKey", primary_key},
      {"int32_value", int32_value},
      {"int64_value", int64_value},
      {"segment1", nullptr},
      {"gene1", nullptr},
   };
}

const std::vector<nlohmann::json> DATA = {
   createData("id_0", 1, 1),
   createData("id_1", 2, 2),
   createData("id_2", nullptr, nullptr),
   createData("id_3", 42, 42),
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "hash test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "int32_value"
      type: "int"
    - name: "int64_value"
      type: "int64"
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

constexpr int64_t HASH_OF_0 = -7160610219483255062LL;
constexpr int64_t HASH_OF_1 = 2717770620714153248LL;
constexpr int64_t HASH_OF_2 = -506827221854816315LL;
constexpr int64_t HASH_OF_5 = -457672154219356963LL;
constexpr int64_t HASH_OF_42 = 3250621881602310087LL;

const QueryTestScenario HASH_INT64_COLUMN_SCENARIO = {
   .name = "HASH_INT64_COLUMN",
   .query = "data.map({h := int64_value.hash()}).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", HASH_OF_1}},
      {{"primaryKey", "id_1"}, {"h", HASH_OF_2}},
      {{"primaryKey", "id_2"}, {"h", nullptr}},
      {{"primaryKey", "id_3"}, {"h", HASH_OF_42}},
   }),
};

// An int32 value hashes like the same number as an int64 value.
const QueryTestScenario HASH_INT32_COLUMN_SCENARIO = {
   .name = "HASH_INT32_COLUMN",
   .query = "data.map({h := int32_value.hash()}).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", HASH_OF_1}},
      {{"primaryKey", "id_1"}, {"h", HASH_OF_2}},
      {{"primaryKey", "id_2"}, {"h", nullptr}},
      {{"primaryKey", "id_3"}, {"h", HASH_OF_42}},
   }),
};

const QueryTestScenario HASH_FUNCTION_CALL_SYNTAX_SCENARIO = {
   .name = "HASH_FUNCTION_CALL_SYNTAX",
   .query = "data.map({h := hash(int64_value)}).filter(h.isNotNull()).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", HASH_OF_1}},
      {{"primaryKey", "id_1"}, {"h", HASH_OF_2}},
      {{"primaryKey", "id_3"}, {"h", HASH_OF_42}},
   }),
};

const QueryTestScenario HASH_LITERAL_SCENARIO = {
   .name = "HASH_LITERAL",
   .query = "data.map({h := hash(5)}).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", HASH_OF_5}},
      {{"primaryKey", "id_1"}, {"h", HASH_OF_5}},
      {{"primaryKey", "id_2"}, {"h", HASH_OF_5}},
      {{"primaryKey", "id_3"}, {"h", HASH_OF_5}},
   }),
};

// 0 does not hash to 0
const QueryTestScenario HASH_ZERO_SCENARIO = {
   .name = "HASH_ZERO",
   .query = "data.map({h := hash(0)}).limit(1).project({h})",
   .expected_query_result = nlohmann::json({{{"h", HASH_OF_0}}}),
};

const QueryTestScenario HASH_NULL_LITERAL_SCENARIO = {
   .name = "HASH_NULL_LITERAL",
   .query = "data.map({h := hash(null::int64)}).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", nullptr}},
      {{"primaryKey", "id_1"}, {"h", nullptr}},
      {{"primaryKey", "id_2"}, {"h", nullptr}},
      {{"primaryKey", "id_3"}, {"h", nullptr}},
   }),
};

// The signed order of the hashes: id_1 (negative), id_0 (positive), id_3 (larger positive).
const QueryTestScenario HASH_ORDER_SCENARIO = {
   .name = "HASH_ORDER",
   .query =
      "data.map({h := int64_value.hash()}).filter(h.isNotNull()).order(by:={h})"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_1"}},
      {{"primaryKey", "id_0"}},
      {{"primaryKey", "id_3"}},
   }),
};

const QueryTestScenario HASH_FILTER_ABOVE_MAP_SCENARIO = {
   .name = "HASH_FILTER_ABOVE_MAP",
   .query = "data.map({h := int64_value.hash()}).filter(h > 0).project({primaryKey})",
   .expected_query_result = nlohmann::json({{{"primaryKey", "id_0"}}, {{"primaryKey", "id_3"}}}),
};

// A filter directly on a table can only compare a column with a literal, so the hash must be
// computed by a map first, as in HASH_FILTER_ABOVE_MAP.
const QueryTestScenario HASH_FILTER_ON_SCAN_SCENARIO = {
   .name = "HASH_FILTER_ON_SCAN",
   .query = "data.filter(int64_value.hash() > 0).project({primaryKey})",
   .expected_error_message =
      "A Comparison expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value",
};

// Two stacked maps are merged into one, which inlines the hash into the upper expression.
const QueryTestScenario HASH_OF_MAPPED_COLUMN_SCENARIO = {
   .name = "HASH_OF_MAPPED_COLUMN",
   .query =
      "data.map({x := int64_value::int64}).map({h := x.hash()})"
      ".filter(h.isNotNull()).project({primaryKey, h})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"h", HASH_OF_1}},
      {{"primaryKey", "id_1"}, {"h", HASH_OF_2}},
      {{"primaryKey", "id_3"}, {"h", HASH_OF_42}},
   }),
};

}  // namespace

QUERY_TEST(
   HashTest,
   TEST_DATA,
   ::testing::Values(
      HASH_INT64_COLUMN_SCENARIO,
      HASH_INT32_COLUMN_SCENARIO,
      HASH_FUNCTION_CALL_SYNTAX_SCENARIO,
      HASH_LITERAL_SCENARIO,
      HASH_ZERO_SCENARIO,
      HASH_NULL_LITERAL_SCENARIO,
      HASH_ORDER_SCENARIO,
      HASH_FILTER_ABOVE_MAP_SCENARIO,
      HASH_FILTER_ON_SCAN_SCENARIO,
      HASH_OF_MAPPED_COLUMN_SCENARIO
   )
);
