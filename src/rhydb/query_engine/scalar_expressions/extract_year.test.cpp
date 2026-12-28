#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json createData(const std::string& primary_key, const nlohmann::json& date) {
   return {
      {"primaryKey", primary_key},
      {"date", date},
      {"indexed_date", date},
      {"segment1", nullptr},
      {"gene1", nullptr},
   };
}

// 2021-01-01 is in ISO week 2020-W53 and 2024-12-30 in 2025-W01, so their ISO years differ from
// their calendar years. 1969-12-31 is the day before the epoch.
const std::vector<nlohmann::json> DATA = {
   createData("id_0", "2021-03-21"),
   createData("id_1", "2021-01-01"),
   createData("id_2", "2024-12-30"),
   createData("id_3", "1969-12-31"),
   createData("id_4", nullptr),
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "extractYear test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "date"
      type: "date"
    - name: "indexed_date"
      type: "date"
      generateIndex: true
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

const QueryTestScenario EXTRACT_YEAR_SCENARIO = {
   .name = "EXTRACT_YEAR",
   .query = "data.map({year := date.extractYear()}).project({primaryKey, year})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}, {"year", 2021}},
      {{"primaryKey", "id_1"}, {"year", 2021}},
      {{"primaryKey", "id_2"}, {"year", 2024}},
      {{"primaryKey", "id_3"}, {"year", 1969}},
      {{"primaryKey", "id_4"}, {"year", nullptr}},
   }),
};

// A date column with an index is dictionary-encoded.
const QueryTestScenario EXTRACT_YEAR_OF_INDEXED_COLUMN_SCENARIO = {
   .name = "EXTRACT_YEAR_OF_INDEXED_COLUMN",
   .query = "data.map({year := indexed_date.extractYear()}).project({primaryKey, year})",
   .expected_query_result = EXTRACT_YEAR_SCENARIO.expected_query_result,
};

const QueryTestScenario EXTRACT_YEAR_OF_LITERAL_SCENARIO = {
   .name = "EXTRACT_YEAR_OF_LITERAL",
   .query = "data.map({year := extractYear('2021-01-01'::date)}).limit(1).project({year})",
   .expected_query_result = nlohmann::json::parse(R"([{"year": 2021}])"),
};

const QueryTestScenario FILTER_ON_MAPPED_YEAR_SCENARIO = {
   .name = "FILTER_ON_MAPPED_YEAR",
   .query = "data.map({year := date.extractYear()}).filter(year >= 2021).project({primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}},
      {{"primaryKey", "id_1"}},
      {{"primaryKey", "id_2"}},
   }),
};

const QueryTestScenario GROUP_BY_YEAR_SCENARIO = {
   .name = "GROUP_BY_YEAR",
   .query =
      "data.filter(date.isNotNull()).group(by:={date.extractYear()}, aggs:={count:=count()})"
      ".order(by:={\"extractYear(date)\"})",
   .expected_query_result = nlohmann::json::parse(R"json([
      {"extractYear(date)": 1969, "count": 1},
      {"extractYear(date)": 2021, "count": 2},
      {"extractYear(date)": 2024, "count": 1}
   ])json"),
};

const QueryTestScenario NON_DATE_INPUT_SCENARIO = {
   .name = "NON_DATE_INPUT",
   .query = "data.map({year := primaryKey.extractYear()})",
   .expected_error_message =
      "extractYear(): the input primaryKey must be a date, but is of type STRING",
};

}  // namespace

QUERY_TEST(
   ExtractYear,
   TEST_DATA,
   ::testing::Values(
      EXTRACT_YEAR_SCENARIO,
      EXTRACT_YEAR_OF_INDEXED_COLUMN_SCENARIO,
      EXTRACT_YEAR_OF_LITERAL_SCENARIO,
      FILTER_ON_MAPPED_YEAR_SCENARIO,
      GROUP_BY_YEAR_SCENARIO,
      NON_DATE_INPUT_SCENARIO
   )
);
