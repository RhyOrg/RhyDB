#include "rhydb/query_engine/command/view_commands.h"

#include <filesystem>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/append/append_exception.h"
#include "rhydb/common/timestamp.h"
#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/rhyql/function_registry.h"
#include "rhydb/query_engine/rhyql/parse_exception.h"
#include "rhydb/query_engine/rhyql/parser.h"
#include "rhydb/query_engine/view_definitions_table.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/test/query_fixture.test.h"

using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::rhyql::ParseException;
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
   auto query_plan = rhydb::query_engine::Planner::planRhyQlQuery(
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

/// Appends rows that createView would reject to the view definitions table (see
/// rhydb::test::appendViewDefinitionRows).
void appendViewDefinitions(
   rhydb::Database& database,
   const std::vector<std::pair<std::string, std::string>>& views
) {
   std::stringstream rows;
   for (const auto& [name, query] : views) {
      rows << nlohmann::json{{"name", name}, {"query", query}}.dump() << "\n";
   }
   rhydb::test::appendViewDefinitionRows(database, rows.str());
}

nlohmann::json storedViews(rhydb::Database& database) {
   return executeQuery(database, "view_definitions.project({name, query}).order({name})");
}

/// `database` saved to and loaded from a temporary directory of its own.
rhydb::Database saveAndLoad(rhydb::Database& database) {
   const auto directory = std::filesystem::temp_directory_path() /
                          fmt::format(
                             "rhydb_view_commands_test_{}_{}",
                             ::testing::UnitTest::GetInstance()->current_test_info()->name(),
                             std::random_device{}()
                          );
   std::filesystem::remove_all(directory);
   database.saveDatabaseState(directory);
   auto loaded = rhydb::Database::loadDatabaseStateFromPath(directory);
   std::filesystem::remove_all(directory);
   if (!loaded.has_value()) {
      throw std::runtime_error("the saved database could not be loaded");
   }
   return loaded.value();
}

bool parses(const std::string& query) {
   try {
      std::ignore = rhydb::query_engine::rhyql::Parser(query).parse();
      return true;
   } catch (const ParseException&) {
      return false;
   }
}

/// `{{a := concat('x', concat('x', ... 'x'))}}.table()` with `depth` calls of concat. The printer
/// writes the method call on the set in call form `table({...})`, one level deeper.
std::string deepTableLiteral(size_t depth) {
   std::string cell = "'x'";
   for (size_t i = 0; i < depth; ++i) {
      cell = fmt::format("concat('x', {})", cell);
   }
   return fmt::format("{{{{a := {}}}}}.table()", cell);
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
      executeQuery(database, "data.filter(country = 'CH').project({key}).order({key})"),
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
   const auto version_before = database.getDataVersionTimestamp();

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
   expectWriteError(
      database,
      "createView(view_definitions, data)",
      "a table named 'view_definitions' already exists"
   );

   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(storedViews(database).size(), 1);
}

TEST(ViewCommands, rejectsAViewThatIsNoName) {
   auto database = makeDatabase();

   expectWriteError(database, "createView(true, data)", "createView(): the view must be a name");
   expectWriteError(database, "createView('v', data)", "createView(): the view must be a name");

   EXPECT_EQ(storedViews(database), nlohmann::json::array());
}

TEST(ViewCommands, replaceIsANamedArgumentOnly) {
   auto database = makeDatabase();

   expectWriteError(
      database, "createView(v, data, true)", "createView() received too many positional arguments"
   );

   EXPECT_EQ(storedViews(database), nlohmann::json::array());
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

TEST(ViewCommands, insertsTheRowsOfAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   std::ignore = executeWrite(
      database,
      "createTable(copy, {key := string, country := string, age := int}, primaryKey := key)"
   );

   std::ignore = executeWrite(database, "swiss.insertInto(copy)");

   EXPECT_EQ(
      executeQuery(database, "copy.project({key}).order({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(ViewCommands, validatesAViewAsAQueryThatNamesIt) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   // A name that must be quoted in a query
   std::ignore = executeWrite(database, "createView(\"old-swiss\", swiss.filter(age > 15))");
   EXPECT_EQ(
      executeQuery(database, "\"old-swiss\".project({key})"),
      nlohmann::json::parse(R"([{"key": "c"}])")
   );
   expectWriteError(
      database,
      "createView(v, data.filter(country.lineageFromTables('CH', swiss, swiss)))",
      "in view 'v' at 1:1: the view 'swiss' can only be used where a query is expected"
   );
}

TEST(ViewCommands, replacesAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(v, data.filter(country = 'CH'))");
   const auto version_before = database.getDataVersionTimestamp();

   std::ignore =
      executeWrite(database, "createView(v, data.filter(country = 'DE'), replace := true)");

   EXPECT_NE(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(
      executeQuery(database, "v.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"json([
         {"name": "v", "query": "data.filter(country = 'DE')"}
      ])json"));
}

TEST(ViewCommands, replacingAViewDeletesAllItsDefinitions) {
   auto database = makeDatabase();
   appendViewDefinitions(database, {{"v", "data"}, {"other", "data"}, {"v", "data.limit(1)"}});

   std::ignore =
      executeWrite(database, "createView(v, data.filter(country = 'DE'), replace := true)");

   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"json([
         {"name": "other", "query": "data"},
         {"name": "v", "query": "data.filter(country = 'DE')"}
      ])json"));
}

TEST(ViewCommands, replaceCreatesAMissingView) {
   auto database = makeDatabase();

   std::ignore =
      executeWrite(database, "createView(v, data.filter(country = 'DE'), replace := true)");

   EXPECT_EQ(
      executeQuery(database, "v.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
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

TEST(ViewCommands, aQueryThatFitsIntoCreateViewStillParsesWhenPrinted) {
   // The printed form of a query can need one level of nesting more than the query (see
   // ast::Expression::toSource()), as the set receiver of the table literal here. But createView
   // nests the query in its argument list, and the call of createView must itself fit into the
   // nesting limit, so the printed query always fits. A query one level too deep for the statement
   // fails to parse as a statement, before anything is stored.
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();
   EXPECT_THAT(
      [&]() {
         std::ignore =
            executeWrite(database, fmt::format("createView(v, {})", deepTableLiteral(96)));
      },
      ThrowsMessage<ParseException>(HasSubstr("Expression is nested too deeply"))
   );
   EXPECT_EQ(storedViews(database), nlohmann::json::array());
   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);

   std::ignore = executeWrite(database, fmt::format("createView(v, {})", deepTableLiteral(95)));
   const auto stored = storedViews(database).at(0).at("query").get<std::string>();
   EXPECT_THAT(stored, StartsWith("table({{a := concat('x', concat('x', "));
   EXPECT_TRUE(parses(stored));
   EXPECT_EQ(executeQuery(database, "v").size(), 1);
}

TEST(ViewCommands, createViewRejectsAPrintedQueryThatDoesNotParseBack) {
   // A statement cannot produce such a query (see the test above), but createView does not rely on
   // that: it parses the stored text back when it validates the view. This printed query of
   // `{!!...!x}.f()`, the deepest set receiver that parses, is one level too deep.
   const std::string printed = "f({" + std::string(97, '!') + "x})";
   ASSERT_TRUE(parses("{" + std::string(97, '!') + "x}.f()"));
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();
   rhydb::query_engine::command::CreateViewCommand command{
      "v", printed, /*replace=*/false, rhydb::common::currentTimestamp()
   };

   EXPECT_THAT(
      [&]() {
         std::ignore = command.execute(database, rhydb::config::QueryOptions{}, "test_request_id");
      },
      ThrowsMessage<IllegalQueryException>(
         HasSubstr("in view 'v' at 1:1: Parse error at 1:102: Expression is nested too deeply")
      )
   );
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

   const auto version_before = database.getDataVersionTimestamp();

   const auto result = executeWrite(database, "dropView(swiss)");

   EXPECT_EQ(result, nlohmann::json({{"droppedView", "swiss"}}));
   EXPECT_NE(database.getDataVersionTimestamp(), version_before);
   expectQueryError(database, "swiss", "table 'swiss' not found in database");
   expectQueryError(
      database, "oldSwiss", "in view 'oldSwiss' at 1:1: table 'swiss' not found in database"
   );
   const auto version_after_drop = database.getDataVersionTimestamp();
   expectWriteError(database, "dropView(swiss)", "dropView(): there is no view named 'swiss'");
   EXPECT_EQ(database.getDataVersionTimestamp(), version_after_drop);
}

TEST(ViewCommands, dropViewRejectsATable) {
   auto database = makeDatabase();
   const auto version_before = database.getDataVersionTimestamp();

   expectWriteError(database, "dropView(data)", "dropView(): there is no view named 'data'");

   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(executeQuery(database, "data").size(), 3);
}

TEST(ViewCommands, viewStatementsAreClassifiedAsWrites) {
   auto database = makeDatabase();
   const auto catalog = rhydb::query_engine::Catalog::fromTables(database.tables);
   const rhydb::query_engine::rhyql::QueryContext context{.catalog = catalog};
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

   expectQueryError(database, "broken", "in view 'broken' at 1:1: Parse error");
   EXPECT_EQ(executeQuery(database, "good.project({key})").size(), 2);
}

TEST(ViewCommands, aBrokenViewDoesNotFailTheLoad) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(good, data.filter(country = 'CH'))");
   appendViewDefinitions(database, {{"broken", "data.filter("}});

   auto loaded = saveAndLoad(database);

   expectQueryError(loaded, "broken", "in view 'broken' at 1:1: Parse error");
   EXPECT_EQ(
      executeQuery(loaded, "good.project({key}).order({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(ViewCommands, aTableNamedLikeTheViewDefinitionsWithOtherColumnsDisablesViews) {
   // As a database whose table of that name predates views
   auto database = makeDatabase();
   const TableName view_definitions{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}};
   database.tables.erase(view_definitions);
   database.schema.tables.erase(view_definitions);
   std::ignore =
      executeWrite(database, "createTable(view_definitions, {key := string}, primaryKey := key)");

   // Loading logs a warning but succeeds
   auto loaded = saveAndLoad(database);

   EXPECT_EQ(executeQuery(loaded, "data").size(), 3);
   expectWriteError(
      loaded,
      "createView(v, data)",
      "createView(): the database has no view definitions table 'view_definitions' with the string "
      "columns 'name' and 'query'"
   );
   EXPECT_EQ(
      rhydb::query_engine::viewLoadWarnings(loaded.tables),
      std::vector<std::string>{
         "The table 'view_definitions' does not have the string columns 'name' and 'query' of the "
         "built-in view definitions table, so views are disabled"
      }
   );

   // It is an ordinary table, which write statements and appends change
   std::ignore = executeWrite(loaded, "table({{key := 'a'}}).insertInto(view_definitions)");
   loaded.appendDataFromString("view_definitions", R"({"key": "b"})");
   std::ignore = executeWrite(loaded, "delete(view_definitions, where := key = 'a')");
   EXPECT_EQ(executeQuery(loaded, "view_definitions"), nlohmann::json::parse(R"([{"key": "b"}])"));
}

TEST(ViewCommands, warnsOnLoadAboutTheViewsThatDoNotParse) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(good, data)");
   EXPECT_TRUE(rhydb::query_engine::viewLoadWarnings(database.tables).empty());

   appendViewDefinitions(database, {{"broken", "data.filter("}});
   const auto warnings = rhydb::query_engine::viewLoadWarnings(database.tables);
   ASSERT_EQ(warnings.size(), 1);
   EXPECT_THAT(
      warnings.at(0),
      StartsWith("The view 'broken' does not parse, queries that use it will fail: Parse error at ")
   );
}

TEST(ViewCommands, appendingToTheViewDefinitionsIsRejected) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   const auto version_before = database.getDataVersionTimestamp();
   const std::string row = R"({"name": "v", "query": "data"})"
                           "\n";
   const std::string expected_message =
      "cannot append: the table 'view_definitions' can only be changed with createView() and "
      "dropView()";

   EXPECT_THAT(
      [&]() { database.appendDataFromString("view_definitions", row); },
      ThrowsMessage<rhydb::append::AppendException>(HasSubstr(expected_message))
   );
   EXPECT_THAT(
      [&]() {
         std::stringstream input{row};
         database.appendData(TableName{"view_definitions"}, input);
      },
      ThrowsMessage<rhydb::append::AppendException>(HasSubstr(expected_message))
   );
   EXPECT_THAT(
      [&]() { database.appendDataFromFile("view_definitions", "/nonexistent/views.ndjson"); },
      ThrowsMessage<rhydb::append::AppendException>(HasSubstr(expected_message))
   );

   EXPECT_EQ(database.getDataVersionTimestamp(), version_before);
   EXPECT_EQ(storedViews(database), nlohmann::json::parse(R"json([
         {"name": "swiss", "query": "data.filter(country = 'CH')"}
      ])json"));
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

TEST(ViewCommands, attributesErrorsToTheViewsTheyOccurIn) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");
   std::ignore = executeWrite(database, "createView(oldSwiss, swiss.filter(age > 15))");
   std::ignore = executeWrite(database, "dropView(swiss)");
   appendViewDefinitions(database, {{"swiss", "data.filter(missing = 1)"}});

   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, "oldSwiss"); },
      ThrowsMessage<IllegalQueryException>(StartsWith(
         "in view 'oldSwiss' at 1:1: in view 'swiss' at 1:1: the left side of a comparison "
         "references unknown column 'missing'"
      ))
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

TEST(ViewCommands, boundsTheDepthOfTheExpandedQuery) {
   auto database = makeDatabase();
   // Each view adds 3 to the depth of the expanded query: `filter(filter(filter(<view>, ...)))`
   const auto make_query = [](int index) {
      return fmt::format("v{}.filter(age > 0).filter(age > 0).filter(age > 0)", index - 1);
   };
   std::ignore = executeWrite(database, "createView(v0, data)");
   for (int i = 1; i <= 65; ++i) {
      std::ignore = executeWrite(database, fmt::format("createView(v{}, {})", i, make_query(i)));
   }
   // `filter(data, (age > 0))` has depth 3, so the expanded query of v65 has depth 3 * 65 + 2
   EXPECT_EQ(executeQuery(database, "v65").size(), 3);

   // The statement nests the query of v66, of depth 200, one level deeper
   expectWriteError(
      database,
      fmt::format("createView(v66, {})", make_query(66)),
      "is nested too deeply, the maximum nesting depth is 200"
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

   expectQueryError(database, "v100", "is nested too deeply, the maximum nesting depth is 200");
}

TEST(ViewCommands, viewsSurviveSaveAndLoad) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   auto loaded = saveAndLoad(database);

   EXPECT_EQ(
      executeQuery(loaded, "swiss.project({key}).order({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(ViewCommands, namesTheViewInErrorsOfTheExpansionOfItsQuery) {
   auto database = makeDatabase();

   // createView rejects the call in the statement already
   expectWriteError(
      database, "createView(w, data.groupBy(by := {country}))", "groupBy() requires argument 'aggs'"
   );
   appendViewDefinitions(database, {{"w", "data.groupBy(by := {country})"}});
   std::ignore = executeWrite(database, "createView(v, data)");
   appendViewDefinitions(database, {{"u", "v.join(w, on := true)"}});

   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, "w"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::StrEq("in view 'w' at 1:1: groupBy() requires argument 'aggs'")
      )
   );
   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, "data.join(w.limit(1), on := true)"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::StrEq("in view 'w' at 1:11: groupBy() requires argument 'aggs'")
      )
   );
   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, "u"); },
      ThrowsMessage<IllegalQueryException>(::testing::StrEq(
         "in view 'u' at 1:1: in view 'w' at 1:1: groupBy() requires argument 'aggs'"
      ))
   );
}

TEST(ViewCommands, viewsInWriteStatements) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   std::ignore = executeWrite(database, "delete(data, where := key.in(swiss.project({key})))");

   EXPECT_EQ(
      executeQuery(database, "data.project({key})"), nlohmann::json::parse(R"([{"key": "b"}])")
   );
   EXPECT_EQ(executeQuery(database, "swiss"), nlohmann::json::array());
}

TEST(ViewCommands, schemaOfAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   EXPECT_EQ(executeQuery(database, "swiss.schema()"), executeQuery(database, "data.schema()"));
   EXPECT_EQ(executeQuery(database, "swiss.schema()").size(), 3);
}

TEST(ViewCommands, viewOverABuiltinTable) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(viewNames, view_definitions.project({name}))");
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   EXPECT_EQ(
      executeQuery(database, "viewNames.order({name})"),
      nlohmann::json::parse(R"([{"name": "swiss"}, {"name": "viewNames"}])")
   );
}

TEST(ViewCommands, theDefinitionsOfAQueryDoNotLeakIntoAView) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(swiss, data.filter(country = 'CH'))");

   EXPECT_EQ(
      executeQuery(
         database,
         "let data := table({{key := 'z', country := 'CH', age := 1}}), "
         "swiss.project({key}).order({key})"
      ),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(ViewCommands, aViewNamedLikeAFunctionDoesNotAffectTheFunction) {
   auto database = makeDatabase();
   std::ignore = executeWrite(database, "createView(groupBy, data.filter(age > 15))");

   EXPECT_EQ(
      executeQuery(
         database, "data.groupBy(by := {country}, aggs := {n := count()}).order({country})"
      ),
      nlohmann::json::parse(R"([{"country": "CH", "n": 2}, {"country": "DE", "n": 1}])")
   );
   EXPECT_EQ(
      executeQuery(database, "groupBy.project({key}).order({key})"),
      nlohmann::json::parse(R"([{"key": "b"}, {"key": "c"}])")
   );
}
