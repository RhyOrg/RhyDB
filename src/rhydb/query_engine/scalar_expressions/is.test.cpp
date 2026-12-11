#include <optional>
#include <string>

#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json optionalToJson(const auto& value) {
   return value.has_value() ? nlohmann::json(value.value()) : nlohmann::json(nullptr);
}

nlohmann::json createData(
   const std::string& primary_key,
   const std::optional<std::string>& string_field,
   const std::optional<std::string>& indexed_string_field,
   const std::optional<int>& int_field,
   const std::optional<bool>& bool_field,
   const std::optional<std::string>& date_field
) {
   return {
      {"primaryKey", primary_key},
      {"stringField", optionalToJson(string_field)},
      {"indexedStringField", optionalToJson(indexed_string_field)},
      {"intField", optionalToJson(int_field)},
      {"boolField", optionalToJson(bool_field)},
      {"dateField", optionalToJson(date_field)},
   };
}

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "test"
  metadata:
   - name: "primaryKey"
     type: "string"
   - name: "stringField"
     type: "string"
   - name: "indexedStringField"
     type: "string"
     generateIndex: true
   - name: "intField"
     type: "int"
   - name: "boolField"
     type: "boolean"
   - name: "dateField"
     type: "date"
  primaryKey: "primaryKey"
)";

const QueryTestData TEST_DATA{
   .ndjson_input_data =
      {
         createData("id_0", "a", "a", 1, true, "2024-01-01"),
         createData("id_1", "b", "a", 2, false, "2024-01-02"),
         createData("id_2", std::nullopt, "a", std::nullopt, std::nullopt, std::nullopt),
         createData("id_3", std::nullopt, std::nullopt, 3, true, "2024-01-01"),
         createData("id_4", "a", std::nullopt, 4, true, "2024-01-04"),
      },
   .database_config = DATABASE_CONFIG,
   .reference_genomes = ReferenceGenomes{{}, {}},
};

nlohmann::json primaryKeys(std::initializer_list<std::string> keys) {
   nlohmann::json result = nlohmann::json::array();
   for (const auto& key : keys) {
      result.push_back({{"primaryKey", key}});
   }
   return result;
}

const QueryTestScenario STRING_COLUMN = {
   .name = "STRING_COLUMN",
   .query = "data.filter(stringField.is('a')).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_4"}),
};

const QueryTestScenario STRING_COLUMN_NEGATED = {
   .name = "STRING_COLUMN_NEGATED",
   .query = "data.filter(!(stringField.is('a'))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_2", "id_3"}),
};

const QueryTestScenario LITERAL_ON_LEFT = {
   .name = "LITERAL_ON_LEFT",
   .query = "data.filter(is('a', stringField)).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_4"}),
};

const QueryTestScenario IS_NULL = {
   .name = "IS_NULL",
   .query = "data.filter(stringField.is(null)).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_2", "id_3"}),
};

const QueryTestScenario NULL_ON_LEFT = {
   .name = "NULL_ON_LEFT",
   .query = "data.filter(is(null, stringField)).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_2", "id_3"}),
};

const QueryTestScenario IS_NULL_NEGATED = {
   .name = "IS_NULL_NEGATED",
   .query = "data.filter(!(stringField.is(null))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_1", "id_4"}),
};

const QueryTestScenario NULL_IS_NULL = {
   .name = "NULL_IS_NULL",
   .query = "data.filter(is(null, null)).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_1", "id_2", "id_3", "id_4"}),
};

const QueryTestScenario INDEXED_STRING_COLUMN = {
   .name = "INDEXED_STRING_COLUMN",
   .query = "data.filter(indexedStringField.is('a')).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_1", "id_2"}),
};

const QueryTestScenario INDEXED_STRING_COLUMN_NEGATED = {
   .name = "INDEXED_STRING_COLUMN_NEGATED",
   .query = "data.filter(!(indexedStringField.is('a'))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_3", "id_4"}),
};

const QueryTestScenario INT_COLUMN_NEGATED = {
   .name = "INT_COLUMN_NEGATED",
   .query = "data.filter(!(intField.is(1))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_2", "id_3", "id_4"}),
};

const QueryTestScenario BOOL_COLUMN_NEGATED = {
   .name = "BOOL_COLUMN_NEGATED",
   .query = "data.filter(!(boolField.is(true))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_2"}),
};

const QueryTestScenario DATE_COLUMN = {
   .name = "DATE_COLUMN",
   .query = "data.filter(dateField.is('2024-01-01'::date)).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_3"}),
};

const QueryTestScenario COLUMN_VS_COLUMN_IN_MAP = {
   .name = "COLUMN_VS_COLUMN_IN_MAP",
   .query = "data.map({same := stringField.is(indexedStringField)}).project({primaryKey, same})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"primaryKey":"id_0","same":true},
      {"primaryKey":"id_1","same":false},
      {"primaryKey":"id_2","same":false},
      {"primaryKey":"id_3","same":true},
      {"primaryKey":"id_4","same":false}
   ])"),
};

const QueryTestScenario NULL_IN_MAP = {
   .name = "NULL_IN_MAP",
   .query = "data.map({missing := stringField.is(null)}).project({primaryKey, missing})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"primaryKey":"id_0","missing":false},
      {"primaryKey":"id_1","missing":false},
      {"primaryKey":"id_2","missing":true},
      {"primaryKey":"id_3","missing":true},
      {"primaryKey":"id_4","missing":false}
   ])"),
};

// The filter references a computed column, so it is evaluated by Arrow above the map
const QueryTestScenario NEGATED_ABOVE_MAP = {
   .name = "NEGATED_ABOVE_MAP",
   .query = "data.map({x := concat(stringField, '')}).filter(!(x.is('a'))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_2", "id_3"}),
};

const QueryTestScenario TWO_COLUMNS_IN_SCAN_FILTER = {
   .name = "TWO_COLUMNS_IN_SCAN_FILTER",
   .query = "data.filter(stringField.is(indexedStringField)).project({primaryKey})",
   .expected_error_message =
      "An is() expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value",
};

}  // namespace

QUERY_TEST(
   Is,
   TEST_DATA,
   ::testing::Values(
      STRING_COLUMN,
      STRING_COLUMN_NEGATED,
      LITERAL_ON_LEFT,
      IS_NULL,
      NULL_ON_LEFT,
      IS_NULL_NEGATED,
      NULL_IS_NULL,
      INDEXED_STRING_COLUMN,
      INDEXED_STRING_COLUMN_NEGATED,
      INT_COLUMN_NEGATED,
      BOOL_COLUMN_NEGATED,
      DATE_COLUMN,
      COLUMN_VS_COLUMN_IN_MAP,
      NULL_IN_MAP,
      NEGATED_ABOVE_MAP,
      TWO_COLUMNS_IN_SCAN_FILTER
   )
);
