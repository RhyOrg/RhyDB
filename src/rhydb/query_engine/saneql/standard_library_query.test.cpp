#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

// Queries calling the definitions of the SaneQL standard library, executed against a database.

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json row(
   const std::string& primary_key,
   const std::string& text,
   const std::string& name
) {
   return {
      {"primaryKey", primary_key},
      {"text", text},
      {"name", name},
      {"segment", nullptr},
      {"other_segment", nullptr},
      {"gene", nullptr},
      {"unaligned_segment", nullptr},
      {"unaligned_other_segment", nullptr},
   };
}

const std::vector<nlohmann::json> DATA = {
   row("id_0", "ACGT", "x"),
   row("id_1", "ACGA", "segment"),
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "text"
      type: "string"
    - name: "name"
      type: "string"
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment", "ACGT"}, {"other_segment", "TTTT"}},
   {{"gene", "MYK*"}},
};

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
};

const QueryTestScenario REFERENCE = {
   .name = "REFERENCE",
   .query = "reference('segment')",
   .expected_query_result = nlohmann::json::parse(R"([{"sequence": "ACGT"}])"),
};

const QueryTestScenario REFERENCE_OF_TYPE = {
   .name = "REFERENCE_OF_TYPE",
   .query = "reference('gene', reference_type := 'amino_acid')",
   .expected_query_result = nlohmann::json::parse(R"([{"sequence": "MYK*"}])"),
};

const QueryTestScenario UNKNOWN_REFERENCE_IS_EMPTY = {
   .name = "UNKNOWN_REFERENCE_IS_EMPTY",
   // `gene` is no nucleotide sequence
   .query = "reference('gene')",
   .expected_query_result = nlohmann::json::array(),
};

// The column `name` of the table and the parameters of reference() do not interfere.
const QueryTestScenario REFERENCE_AS_SUBQUERY = {
   .name = "REFERENCE_AS_SUBQUERY",
   .query = "data.filter(text.in(reference('segment'))).project({primaryKey, name})",
   .expected_query_result = nlohmann::json::parse(R"([{"primaryKey": "id_0", "name": "x"}])"),
};

const QueryTestScenario QUERY_DEFINITION_SHADOWS_LIBRARY = {
   .name = "QUERY_DEFINITION_SHADOWS_LIBRARY",
   .query =
      "let reference(n scalar) := data.filter(name = n).project({primaryKey}),\n"
      "reference('segment')",
   .expected_query_result = nlohmann::json::parse(R"([{"primaryKey": "id_1"}])"),
};

const QueryTestScenario GROUP_BY = {
   .name = "GROUP_BY",
   .query = "data.groupBy(by := {name}, aggs := {count := count()}).order(by := {name})",
   .expected_query_result =
      nlohmann::json::parse(R"([{"name": "segment", "count": 1}, {"name": "x", "count": 1}])"),
};

// An error in the body of a definition names the definition, as the body is not in the query.
const QueryTestScenario ERROR_NAMES_THE_DEFINITION = {
   .name = "ERROR_NAMES_THE_DEFINITION",
   .query =
      "let lookup(n scalar) := data.filter(text.in(reference(n).filter(missing))),\n"
      "lookup('segment').project({primaryKey})",
   .expected_error_message =
      "in lookup(...) at 2:1: filter references unknown column 'missing' at 2:1",
};

}  // namespace

QUERY_TEST(
   StandardLibraryQueryTest,
   TEST_DATA,
   ::testing::Values(
      REFERENCE,
      REFERENCE_OF_TYPE,
      UNKNOWN_REFERENCE_IS_EMPTY,
      REFERENCE_AS_SUBQUERY,
      QUERY_DEFINITION_SHADOWS_LIBRARY,
      ERROR_NAMES_THE_DEFINITION,
      GROUP_BY
   )
)
