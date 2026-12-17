#include "rhydb/query_engine/command/view_commands.h"

#include <filesystem>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/saneql/function_registry.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/test/query_fixture.test.h"

using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::command::findUnparsableViews;
using rhydb::schema::TableName;
using ::testing::HasSubstr;
using ::testing::StartsWith;
using ::testing::ThrowsMessage;

namespace {

nlohmann::json executeWrite(rhydb::Database& database, const std::string& statement) {
   return rhydb::test::writeResultToJson(
      database.executeWrite(statement, rhydb::config::QueryOptions{}, "test_request_id")
   );
}

nlohmann::json executeQuery(rhydb::Database& database, const std::string& query) {
   auto query_plan = rhydb::query_engine::Planner::planSaneqlQuery(
      query, database.tables, rhydb::config::QueryOptions{}, "test_request_id"
   );
   return rhydb::test::executeQueryToJsonArray(query_plan);
}

void expectWriteError(
   rhydb::Database& database,
   const std::string& statement,
   const std::string& expected_message_part
) {
   EXPECT_THAT(
      [&]() { std::ignore = executeWrite(database, statement); },
      ThrowsMessage<IllegalQueryException>(HasSubstr(expected_message_part))
   );
}

void expectQueryError(
   rhydb::Database& database,
   const std::string& query,
   const std::string& expected_message_part
) {
   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, query); },
      ThrowsMessage<IllegalQueryException>(HasSubstr(expected_message_part))
   );
}

rhydb::Database makeDatabase() {
   rhydb::Database database;
   std::ignore = executeWrite(
      database,
      "createTable(data, {key := string, country := string, age := int}, primaryKey := key)"
   );
   std::stringstream data;
   data << R"({"key":"a","country":"CH","age":10})"
        << "\n"
        << R"({"key":"b","country":"DE","age":20})"
        << "\n"
        << R"({"key":"c","country":"CH","age":30})"
        << "\n";
   database.appendData(TableName{"data"}, data);
   return database;
}

/// Appends rows to the view definitions table directly, as createView would reject them.
void appendViewDefinitions(
   rhydb::Database& database,
   const std::vector<std::pair<std::string, std::string>>& views
) {
   std::stringstream rows;
   for (const auto& [name, query] : views) {
      rows << nlohmann::json{{"name", name}, {"query", query}}.dump() << "\n";
   }
   database.appendData(TableName{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}}, rows);
}

nlohmann::json storedViews(rhydb::Database& database) {
   return executeQuery(database, "view_definitions.project({name, query}).order({name})");
}

}  // namespace

TEST(ViewCommands, createdViewIsQueryableLikeATable) {
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();

   const auto result = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   EXPECT_EQ(result, nlohmann::json({{"createdView", "swiss"}}));
   EXPECT_NE(database.getDataVersionTimestamp(), version_before);
   EXPECT_FALSE(database.tables.contains(TableName{"swiss"}));
   EXPECT_EQ(
      executeQuery(database, "swiss.filter(age > 15).project({key})"),
      nlohmann::json::parse(R"([{"key": "c"}])")
   );
   EXPECT_EQ(
      executeQuery(database, "swiss.group(by := {country}, aggs := {n := count()})"),
      nlohmann::json::parse(R"([{"country": "CH", "n": 2}])")
   );
}

TEST(ViewCommands, viewIsStoredAsPrinted) {
   auto database = makeDatabase();
   std::ignore = executeWrite(
      database, "createView(swiss,\n   data.filter(country = 'CH')  .project({key,age})  )"
   );
   std::ignore =
      executeWrite(database, "createView(query := data.filter(\"age\" >= -1), view := named)");

   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"json([
         {"name": "named", "query": "data.filter(age >= -1)"},
         {"name": "swiss", "query": "data.filter(country = 'CH').project({key, age})"}
      ])json"));
}

TEST(ViewCommands, keepsTheCallsOfTheStandardLibrary) {
   auto database = makeDatabase();
   std::ignore = executeWrite(
      database, "createView(groups, data.groupBy(by := {country}, aggs := {n := count()}))"
   );

   EXPECT_EQ(
      storedViews(database),
      nlohmann::json::parse(
         R"json([{"name": "groups", "query": "data.groupBy(by := {country}, aggs := {n := count()})"}])json"
      )
   );
   EXPECT_EQ(
      executeQuery(database, "groups.order({country})"),
      nlohmann::json::parse(R"([{"country": "CH", "n": 2}, {"country": "DE", "n": 1}])")
   );
}

TEST(ViewCommands, rejectsStatementsWithDefinitions) {
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();

   expectWriteError(
      database,
      "let old(t table) := t.filter(age > 15), createView(oldData, data.old())",
      "createView(): the statement must not define `let`s; a view's query can only use the "
      "standard library, tables and other views"
   );

   EXPECT_EQ(storedViews(database), nlohmann::json::array());
   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
}

TEST(ViewCommands, viewsCanUseOtherViews) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   std::ignore = executeWrite(database, "createView(oldSwiss, swiss.filter(age > 15))");

   EXPECT_EQ(
      executeQuery(database, "oldSwiss.project({key})"), nlohmann::json::parse(R"([{"key": "c"}])")
   );
   EXPECT_EQ(
      executeQuery(
         database,
         "data.join(swiss.map({k := key}).project({k}), on := key = k).project({key}).order({key})"
      ),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(ViewCommands, viewNamesDoNotAffectColumnNames) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(country, data.filter(country = 'DE'))");

   EXPECT_EQ(
      executeQuery(database, "data.filter(country = 'CH').project({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
   EXPECT_EQ(
      executeQuery(database, "country.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
}

TEST(ViewCommands, definitionsOfAQueryShadowViews) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   EXPECT_EQ(
      executeQuery(database, "let swiss := data.filter(country = 'DE'), swiss.project({key})"),
      nlohmann::json::parse(R"([{"key": "b"}])")
   );
}

TEST(ViewCommands, rejectsNamesOfTablesAndViews) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   expectWriteError(
      database, "createView(data, data.filter(age > 1))", "a table named 'data' already exists"
   );
   expectWriteError(
      database,
      "createView(reference_genomes, data)",
      "a table named 'reference_genomes' already exists"
   );
   expectWriteError(
      database,
      "createView(swiss, data.filter(age > 1))",
      "a view named 'swiss' already exists, use `replace := true` to replace it"
   );
   expectWriteError(
      database, "createTable(swiss, {key := string})", "a view named 'swiss' already exists"
   );
   expectWriteError(
      database, "createView(\"a.b\", data)", "may only contain letters, digits, '_' and '-'"
   );
}

TEST(ViewCommands, rejectsWritesIntoAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   const auto version_before = database.getDataVersionTimestamp();

   expectWriteError(
      database,
      "table({{key := 'd', country := 'CH', age := 40}}).insertInto(swiss)",
      "insertInto(): 'swiss' is a view, not a table"
   );
   expectWriteError(
      database, "update(swiss, {age := 1})", "update(): 'swiss' is a view, not a table"
   );
   expectWriteError(database, "delete(swiss)", "delete(): 'swiss' is a view, not a table");

   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(executeQuery(database, "data").size(), 3);
}

TEST(ViewCommands, replacesAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(v, data.filter(country = 'CH'))");

   std::ignore =
      executeWrite(database, "createView(v, data.filter(country = 'DE'), replace := true)");

   EXPECT_EQ(
      executeQuery(database, "v.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
   EXPECT_EQ(storedViews(database).size(), 1);
}

TEST(ViewCommands, rejectsInvalidQueriesWithoutChangingTheDatabase) {
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();

   expectWriteError(
      database, "createView(v, data.filter(missing = 1))", "unknown column 'missing'"
   );
   expectWriteError(database, "createView(v, missing)", "table 'missing' not found in database");
   expectWriteError(database, "createView(v, 1 = 1)", "expected table reference or function call");

   EXPECT_EQ(storedViews(database), nlohmann::json::array());
   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
}

TEST(ViewCommands, rejectsViewsThatReferToThemselves) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(a, data)");
   std::ignore = executeWrite(database, "createView(b, a.filter(age > 15))");

   expectWriteError(
      database,
      "createView(a, a.filter(age > 1), replace := true)",
      "the view 'a' refers to itself: a -> a"
   );
   expectWriteError(
      database, "createView(a, b, replace := true)", "the view 'a' refers to itself: a -> b -> a"
   );
   EXPECT_EQ(executeQuery(database, "b.project({key})").size(), 2);
}

TEST(ViewCommands, dropsAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   std::ignore = executeWrite(database, "createView(oldSwiss, swiss.filter(age > 15))");

   const auto result = executeWrite(database, "dropView(swiss)");

   EXPECT_EQ(result, nlohmann::json({{"droppedView", "swiss"}}));
   expectQueryError(database, "swiss", "table 'swiss' not found in database");
   expectQueryError(
      database, "oldSwiss", "in view 'oldSwiss': table 'swiss' not found in database"
   );
   expectWriteError(database, "dropView(swiss)", "dropView(): there is no view named 'swiss'");
}

TEST(ViewCommands, readEndpointRejectsViewStatements) {
   auto database = makeDatabase();
   const auto catalog = rhydb::query_engine::Catalog::fromTables(database.tables);
   const rhydb::query_engine::saneql::QueryContext context{.catalog = catalog};
   EXPECT_TRUE(
      std::holds_alternative<rhydb::query_engine::command::WriteCommandPtr>(
         rhydb::query_engine::command::parseRequest("createView(v, data)", context)
      )
   );
   EXPECT_TRUE(
      std::holds_alternative<rhydb::query_engine::command::WriteCommandPtr>(
         rhydb::query_engine::command::parseRequest("dropView(v)", context)
      )
   );
}

TEST(ViewCommands, brokenViewOnlyFailsTheQueriesThatUseIt) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(good, data.filter(country = 'CH'))");
   // As if the stored query was broken by a change of the language
   appendViewDefinitions(database, {{"broken", "data.filter("}});

   expectQueryError(database, "broken", "in view 'broken': Parse error");
   EXPECT_EQ(executeQuery(database, "good.project({key})").size(), 2);
   const auto unparsable =
      findUnparsableViews(rhydb::query_engine::Catalog::fromTables(database.tables));
   ASSERT_EQ(unparsable.size(), static_cast<size_t>(1));
   EXPECT_EQ(unparsable.front().first, "broken");
}

TEST(ViewCommands, onlyCreateViewAndDropViewChangeTheViewDefinitions) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   const auto version_before = database.getDataVersionTimestamp();

   expectWriteError(
      database,
      "table({{name := 'v', query := 'data'}}).insertInto(view_definitions)",
      "insertInto(): the table 'view_definitions' can only be changed with createView() and "
      "dropView()"
   );
   expectWriteError(
      database,
      "update(view_definitions, {query := 'data'})",
      "update(): the table 'view_definitions' can only be changed with createView() and dropView()"
   );
   expectWriteError(
      database,
      "delete(view_definitions)",
      "delete(): the table 'view_definitions' can only be changed with createView() and dropView()"
   );

   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(storedViews(database).size(), 1);
}

TEST(ViewCommands, theFirstOfDuplicateDefinitionsDefinesTheView) {
   auto database = makeDatabase();
   appendViewDefinitions(
      database, {{"v", "data.filter(country = 'DE')"}, {"v", "data.filter(country = 'CH')"}}
   );

   EXPECT_EQ(
      executeQuery(database, "v.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
}

TEST(ViewCommands, rejectsViewsThatReferToThemselvesThroughASubquery) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(a, data)");

   expectWriteError(
      database,
      "createView(a, data.filter(key.in(a.project({key}))), replace := true)",
      "the view 'a' refers to itself: a -> a"
   );
   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"([{"name": "a", "query": "data"}])"));
}

TEST(ViewCommands, attributesErrorsToTheInnermostView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   std::ignore = executeWrite(database, "createView(oldSwiss, swiss.filter(age > 15))");
   std::ignore = executeWrite(database, "dropView(swiss)");
   appendViewDefinitions(database, {{"swiss", "data.filter(missing = 1)"}});

   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, "oldSwiss"); },
      ThrowsMessage<IllegalQueryException>(StartsWith("in view 'swiss': "))
   );
}

TEST(ViewCommands, createViewAsAMethodCallIsCalledOnTheViewName) {
   auto database = makeDatabase();
   // The receiver is the first argument, i.e. the view
   std::ignore = executeWrite(database, "swiss.createView(data.filter(country = 'CH'))");

   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"json([
         {"name": "swiss", "query": "data.filter(country = 'CH')"}
      ])json"));
   EXPECT_EQ(executeQuery(database, "swiss").size(), 2);

   expectWriteError(
      database, "data.limit(1).createView(v)", "createView(): the view must be a name"
   );
}

TEST(ViewCommands, moderatelyNestedViewsWork) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(v0, data)");
   for (int i = 1; i <= 20; ++i) {
      std::ignore = executeWrite(
         database, fmt::format("createView(v{}, v{}.filter(age > 0).filter(age > 0))", i, i - 1)
      );
   }

   EXPECT_EQ(executeQuery(database, "v20").size(), 3);
}

TEST(ViewCommands, boundsTheCombinedDepthOfNestedViews) {
   auto database = makeDatabase();
   // Each query has depth 5: `filter(filter(filter(<view>, age > 0), ...), ...)`
   const auto make_query = [](int index) {
      return fmt::format("v{}.filter(age > 0).filter(age > 0).filter(age > 0)", index - 1);
   };
   std::ignore = executeWrite(database, "createView(v0, data)");
   for (int i = 1; i <= 39; ++i) {
      std::ignore = executeWrite(database, fmt::format("createView(v{}, {})", i, make_query(i)));
   }
   // v0 has depth 1, so the queries of v0 to v39 have a combined depth of 196
   EXPECT_EQ(executeQuery(database, "v39").size(), 3);

   expectWriteError(
      database,
      fmt::format("createView(v40, {})", make_query(40)),
      "have a combined nesting depth of 201, the maximum is 200"
   );
}

TEST(ViewCommands, deeplyNestedViewsFailInsteadOfOverflowingTheStack) {
   auto database = makeDatabase();
   // Views with queries as deep as the parser allows, nested in each other, as only stored views
   // can be (createView rejects them)
   std::vector<std::pair<std::string, std::string>> views{{"v0", "data"}};
   for (int i = 1; i <= 100; ++i) {
      std::string query = fmt::format("v{}", i - 1);
      for (int filter = 0; filter < 90; ++filter) {
         query += ".filter(age > 0)";
      }
      views.emplace_back(fmt::format("v{}", i), query);
   }
   appendViewDefinitions(database, views);

   expectQueryError(database, "v100", "the maximum is 200");
}

TEST(ViewCommands, viewsSurviveSaveAndLoad) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   const auto directory = std::filesystem::temp_directory_path() / "rhydb_view_commands_test";
   std::filesystem::remove_all(directory);
   database.saveDatabaseState(directory);
   auto loaded = rhydb::Database::loadDatabaseStateFromPath(directory);
   std::filesystem::remove_all(directory);

   ASSERT_TRUE(loaded.has_value());
   EXPECT_EQ(
      executeQuery(*loaded, "swiss.project({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}
