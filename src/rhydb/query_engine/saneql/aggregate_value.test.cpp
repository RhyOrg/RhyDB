#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/saneql/ast_to_query.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json alignedSequence(const std::string& sequence) {
   return {{"sequence", sequence}, {"insertions", nlohmann::json::array()}};
}

const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"country", "Switzerland"},
      {"age", 5},
      {"coverage", 0.5},
      {"date", "2021-03-01"},
      {"segment1", alignedSequence("ACGT")},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"country", "Switzerland"},
      {"age", 7},
      {"coverage", 1.25},
      {"date", "2021-01-01"},
      {"segment1", alignedSequence("CCGT")},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_2"},
      {"country", "Germany"},
      {"age", nullptr},
      {"coverage", nullptr},
      {"date", nullptr},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_3"},
      {"country", "Germany"},
      {"age", 10},
      {"coverage", 2.0},
      {"date", "2021-02-01"},
      {"segment1", alignedSequence("ACGA")},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "aggregate value test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "country"
      type: "string"
    - name: "age"
      type: "int"
    - name: "coverage"
      type: "float"
    - name: "date"
      type: "date"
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

nlohmann::json primaryKeys(const std::vector<std::string>& keys) {
   auto result = nlohmann::json::array();
   for (const auto& key : keys) {
      result.push_back({{"primaryKey", key}});
   }
   return result;
}

// As a whole query, aggregate() returns one row whose column is named after the aggregate
const QueryTestScenario WHOLE_QUERY_COUNT = {
   .name = "WHOLE_QUERY_COUNT",
   .query = "data.aggregate(count())",
   .expected_query_result = nlohmann::json::parse(R"json([{"count()": 4}])json"),
};

const QueryTestScenario WHOLE_QUERY_FUNCTION_SYNTAX = {
   .name = "WHOLE_QUERY_FUNCTION_SYNTAX",
   .query = "aggregate(data, min(age))",
   .expected_query_result = nlohmann::json::parse(R"json([{"min(age)": 5}])json"),
};

const QueryTestScenario WHOLE_QUERY_OVER_NO_ROWS = {
   .name = "WHOLE_QUERY_OVER_NO_ROWS",
   .query = "data.filter(country = 'Italy').aggregate(max(age))",
   .expected_query_result = nlohmann::json::parse(R"json([{"max(age)": null}])json"),
};

const QueryTestScenario FILTER_ON_INT = {
   .name = "FILTER_ON_INT",
   .query =
      "data.filter(age > data.aggregate(min(age))).project({primaryKey}).order(by:={primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_3"}),
};

// Two rows are from Germany, and the ages 5, 7 and 10 are greater than 2
const QueryTestScenario FILTER_ON_COUNT = {
   .name = "FILTER_ON_COUNT",
   .query =
      "data.filter(age > data.filter(country = 'Germany').aggregate(count()))"
      ".project({primaryKey}).order(by:={primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_1", "id_3"}),
};

// The exact count, which a filter only compares
const QueryTestScenario COUNT_IN_MAP = {
   .name = "COUNT_IN_MAP",
   .query =
      "data.filter(primaryKey = 'id_0')"
      ".map({germans := data.filter(country = 'Germany').aggregate(count())})"
      ".project({primaryKey, germans})",
   .expected_query_result = nlohmann::json::parse(R"([{"primaryKey": "id_0", "germans": 2}])"),
};

const QueryTestScenario FILTER_ON_FLOAT = {
   .name = "FILTER_ON_FLOAT",
   .query = "data.filter(coverage >= data.aggregate(max(coverage))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_3"}),
};

const QueryTestScenario FILTER_ON_STRING = {
   .name = "FILTER_ON_STRING",
   .query =
      "data.filter(country = data.aggregate(max(country))).project({primaryKey})"
      ".order(by:={primaryKey})",
   .expected_query_result = primaryKeys({"id_0", "id_1"}),
};

const QueryTestScenario FILTER_ON_DATE = {
   .name = "FILTER_ON_DATE",
   .query =
      "data.filter(date < data.aggregate(max(date))).project({primaryKey})"
      ".order(by:={primaryKey})",
   .expected_query_result = primaryKeys({"id_1", "id_3"}),
};

// The aggregate of another table, here a table literal
const QueryTestScenario FILTER_ON_OTHER_TABLE = {
   .name = "FILTER_ON_OTHER_TABLE",
   .query = "data.filter(age = table({{a:=3}, {10}}).aggregate(max(a))).project({primaryKey})",
   .expected_query_result = primaryKeys({"id_3"}),
};

const QueryTestScenario NESTED = {
   .name = "NESTED",
   .query =
      "data.filter(age > data.filter(age < data.aggregate(max(age))).aggregate(max(age)))"
      ".project({primaryKey})",
   .expected_query_result = primaryKeys({"id_3"}),
};

const QueryTestScenario IN_MAP = {
   .name = "IN_MAP",
   .query =
      "data.map({oldest := data.aggregate(max(age)), first := data.aggregate(min(date))})"
      ".project({primaryKey, oldest, first}).order(by:={primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"primaryKey": "id_0", "oldest": 10, "first": "2021-01-01"},
      {"primaryKey": "id_1", "oldest": 10, "first": "2021-01-01"},
      {"primaryKey": "id_2", "oldest": 10, "first": "2021-01-01"},
      {"primaryKey": "id_3", "oldest": 10, "first": "2021-01-01"}
   ])"),
};

// A null value is a null literal
const QueryTestScenario NULL_IN_MAP = {
   .name = "NULL_IN_MAP",
   .query =
      "data.filter(primaryKey = 'id_0')"
      ".map({oldest := data.filter(country = 'Italy').aggregate(max(age))})"
      ".project({primaryKey, oldest})",
   .expected_query_result = nlohmann::json::parse(R"([{"primaryKey": "id_0", "oldest": null}])"),
};

// ... which a comparison rejects, as it rejects a literal null
const QueryTestScenario NULL_IN_FILTER = {
   .name = "NULL_IN_FILTER",
   .query = "data.filter(age > data.filter(country = 'Italy').aggregate(min(age)))",
   .expected_error_message =
      "Unsupported value type in comparison with column 'age': the value must be an int, float, "
      "date, string, bool, or binary literal",
};

const QueryTestScenario LITERAL_NULL_IN_FILTER = {
   .name = "LITERAL_NULL_IN_FILTER",
   .query = "data.filter(age > null::int32)",
   .expected_error_message = NULL_IN_FILTER.expected_error_message,
};

const QueryTestScenario RECORD_ARGUMENT = {
   .name = "RECORD_ARGUMENT",
   .query = "data.filter(age > data.aggregate({m:=min(age)}))",
   .expected_error_message =
      "aggregate() expects a single aggregate function call like count() or min(age), got "
      "{m:=min(age)} at 1:34",
};

const QueryTestScenario RECORD_ARGUMENT_WHOLE_QUERY = {
   .name = "RECORD_ARGUMENT_WHOLE_QUERY",
   .query = "data.aggregate({n:=count()})",
   .expected_error_message =
      "aggregate() expects a single aggregate function call like count() or min(age), got "
      "{n:=count()} at 1:16",
};

const QueryTestScenario NON_AGGREGATE_ARGUMENT = {
   .name = "NON_AGGREGATE_ARGUMENT",
   .query = "data.filter(age > data.aggregate(age))",
   .expected_error_message =
      "aggregate() expects a single aggregate function call like count() or min(age), got age "
      "at 1:34",
};

const QueryTestScenario NON_AGGREGATE_FUNCTION = {
   .name = "NON_AGGREGATE_FUNCTION",
   .query = "data.aggregate(isNull(age))",
   .expected_error_message =
      "unknown aggregate function 'isNull'. Valid functions: count, sum, min, max",
};

const QueryTestScenario CORRELATED_AGGREGATE_ARGUMENT = {
   .name = "CORRELATED_AGGREGATE_ARGUMENT",
   .query = "data.filter(age > table({{a:=1}}).aggregate(max(age)))",
   .expected_error_message =
      "source column age is not present in the input's output schema; aggregate() cannot refer "
      "to 'age', a column of the outer table: only uncorrelated subqueries are supported",
};

const QueryTestScenario CORRELATED_INNER_FILTER = {
   .name = "CORRELATED_INNER_FILTER",
   .query = "data.filter(age > table({{a:=1}}).filter(a < age).aggregate(max(a)))",
   .expected_error_message =
      "the right side of a comparison references unknown column 'age' at 1:46; aggregate() cannot "
      "refer to 'age', a column of the outer table: only uncorrelated subqueries are supported",
};

const QueryTestScenario CORRELATED_IN_ARGUMENT = {
   .name = "CORRELATED_IN_ARGUMENT",
   .query = "data.filter(age > table({{a:=1}}).filter(age.in({1})).aggregate(max(a)))",
   .expected_error_message =
      "The database does not contain the column 'age'; aggregate() cannot refer to 'age', a "
      "column of the outer table: only uncorrelated subqueries are supported",
};

const QueryTestScenario CORRELATED_PROJECT = {
   .name = "CORRELATED_PROJECT",
   .query = "data.filter(age > table({{a:=1}}).project({age}).aggregate(max(age)))",
   .expected_error_message =
      "project field 'age' is not present in the input's output schema; aggregate() cannot refer "
      "to 'age', a column of the outer table: only uncorrelated subqueries are supported",
};

// A column that the subquery does not have and the outer table does not have either is the usual
// error
const QueryTestScenario UNKNOWN_COLUMN_IN_SUBQUERY = {
   .name = "UNKNOWN_COLUMN_IN_SUBQUERY",
   .query = "data.filter(age > data.aggregate(max(nope)))",
   .expected_error_message = "source column nope is not present in the input's output schema",
};

// The error keeps naming the definition whose body it stems from
const QueryTestScenario CORRELATED_IN_DEFINITION = {
   .name = "CORRELATED_IN_DEFINITION",
   .query =
      "let other := table({{a:=1}}).filter(a < age),\n"
      "data.filter(age > other.aggregate(max(a)))",
   .expected_error_message =
      "in other(...) at 2:19: the right side of a comparison references unknown column 'age' at "
      "2:19; aggregate() cannot refer to 'age', a column of the outer table: only uncorrelated "
      "subqueries are supported",
};

// The aggregate() itself is in the body of a definition, which the error names once
const QueryTestScenario CORRELATED_AGGREGATE_IN_DEFINITION = {
   .name = "CORRELATED_AGGREGATE_IN_DEFINITION",
   .query =
      "let m := table({{a:=1}}).filter(a < age).aggregate(max(a)),\n"
      "data.filter(age > m)",
   .expected_error_message =
      "in m(...) at 2:19: the right side of a comparison references unknown column 'age' at "
      "2:19; aggregate() cannot refer to 'age', a column of the outer table: only uncorrelated "
      "subqueries are supported",
};

// between() infers its type from the written bounds, so it does not accept aggregate() yet. Expect
// this to change with the rework of between()
const QueryTestScenario BETWEEN_NOT_SUPPORTED_YET = {
   .name = "BETWEEN_NOT_SUPPORTED_YET",
   .query = "data.filter(age.between(data.aggregate(min(age)), data.aggregate(max(age))))",
   .expected_error_message =
      "Could not infer type of between expression. From-value or to-value needs to be a typed "
      "non-null value, got from: 'aggregate(data, min(age))' to: 'aggregate(data, max(age))'",
};

}  // namespace

QUERY_TEST(
   AggregateValue,
   TEST_DATA,
   ::testing::Values(
      WHOLE_QUERY_COUNT,
      WHOLE_QUERY_FUNCTION_SYNTAX,
      WHOLE_QUERY_OVER_NO_ROWS,
      FILTER_ON_INT,
      FILTER_ON_COUNT,
      COUNT_IN_MAP,
      FILTER_ON_FLOAT,
      FILTER_ON_STRING,
      FILTER_ON_DATE,
      FILTER_ON_OTHER_TABLE,
      NESTED,
      IN_MAP,
      NULL_IN_MAP,
      NULL_IN_FILTER,
      LITERAL_NULL_IN_FILTER,
      RECORD_ARGUMENT,
      RECORD_ARGUMENT_WHOLE_QUERY,
      NON_AGGREGATE_ARGUMENT,
      NON_AGGREGATE_FUNCTION,
      CORRELATED_AGGREGATE_ARGUMENT,
      CORRELATED_INNER_FILTER,
      CORRELATED_IN_ARGUMENT,
      CORRELATED_PROJECT,
      UNKNOWN_COLUMN_IN_SUBQUERY,
      CORRELATED_IN_DEFINITION,
      CORRELATED_AGGREGATE_IN_DEFINITION,
      BETWEEN_NOT_SUPPORTED_YET
   )
);

namespace {

std::shared_ptr<rhydb::Database> makeDatabase() {
   auto database = std::make_shared<rhydb::Database>();
   rhydb::initialize::Initializer::createTableInDatabase(
      rhydb::schema::TableName::getDefault(),
      rhydb::config::DatabaseConfig::getValidatedConfig(DATABASE_CONFIG),
      REFERENCE_GENOMES,
      {},
      {},
      /*without_unaligned_sequences=*/true,
      *database
   );
   std::stringstream ndjson;
   for (const auto& object : DATA) {
      ndjson << object.dump() << "\n";
   }
   database->appendData(rhydb::schema::TableName::getDefault(), ndjson);
   return database;
}

rhydb::query_engine::operators::QueryNodePtr queryTree(
   const rhydb::Database& database,
   const std::string& query
) {
   return rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      query,
      rhydb::query_engine::saneql::QueryContext{
         .catalog = rhydb::query_engine::Catalog::fromTables(database.tables),
      }
   );
}

nlohmann::json optimizedTree(const rhydb::Database& database, const std::string& query) {
   return rhydb::query_engine::Planner::optimize(queryTree(database, query), "test")->toJson();
}

rhydb::schema::DataTypePtr mapColumnType(
   const rhydb::Database& database,
   const std::string& query,
   const std::string& column_name
) {
   const auto schema = queryTree(database, query)->getOutputSchema();
   const auto found =
      std::ranges::find_if(schema, [&](const auto& column) { return column.name == column_name; });
   EXPECT_NE(found, schema.end()) << query;
   return found == schema.end() ? nullptr : found->type;
}

}  // namespace

// The value is a literal by the time the query is optimized, so a sequence comparison with it is
// still pushed into the table scan, where it becomes the sequence index (SymbolEquals) filter
TEST(AggregateValueTree, isALiteralForTheSequenceIndexRewrite) {
   const auto database = makeDatabase();
   const auto with_aggregate = optimizedTree(
      *database, "data.filter(segment1[1] <> table({{s:='A'}, {'C'}}).aggregate(min(s)))"
   );
   EXPECT_EQ(with_aggregate, optimizedTree(*database, "data.filter(segment1[1] <> 'A')"));
   // Below the map decompressing the sequences
   EXPECT_EQ(with_aggregate["child"]["type"], "TableScan");
   EXPECT_EQ(with_aggregate["child"]["filter"], "And(segment1.at(1) <> 'A' & true)");
}

// The type of a mapped value does not depend on the data: max of an int32 column is an int32
// whether it is a value or null
TEST(AggregateValueTree, keepsTheColumnTypeWhetherNullOrNot) {
   using rhydb::schema::DataType;
   const auto database = makeDatabase();
   EXPECT_EQ(
      mapColumnType(*database, "data.map({m := data.aggregate(max(age))})", "m"), DataType::INT32
   );
   EXPECT_EQ(
      mapColumnType(
         *database, "data.map({m := data.filter(country = 'Italy').aggregate(max(age))})", "m"
      ),
      DataType::INT32
   );
}
