#include "rhydb/query_engine/catalog.h"

#include <optional>
#include <string>
#include <tuple>

#include <gtest/gtest.h>

#include "rhydb/database.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/test/query_fixture.test.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::ViewDefinition;
using rhydb::schema::TableName;

namespace {

void executeWrite(rhydb::Database& database, const std::string& statement) {
   std::ignore = database.executeWrite(statement, rhydb::config::QueryOptions{}, "test_request_id");
}

/// A database with the table `data` and the rows `rows` (NDJSON with the fields `name` and
/// `query`) in the view definitions table.
rhydb::Database makeDatabase(const std::string& rows) {
   rhydb::Database database;
   executeWrite(database, "createTable(data, {key := string}, primaryKey := key)");
   rhydb::test::appendViewDefinitionRows(database, rows);
   return database;
}

std::optional<std::string> viewQuery(const ViewDefinition* view) {
   if (view == nullptr) {
      return std::nullopt;
   }
   return view->query;
}

}  // namespace

TEST(Catalog, findsTablesAndTheViewsOfTheViewDefinitionsTable) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": "w", "query": "v.filter(key = 'a')"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(catalog.findTable("data"), database.tables.at(TableName{"data"}));
   EXPECT_EQ(viewQuery(catalog.findView("v")), "data");
   EXPECT_EQ(viewQuery(catalog.findView("w")), "v.filter(key = 'a')");
   EXPECT_EQ(catalog.findView("w")->name, "w");
   EXPECT_EQ(catalog.findView("missing"), nullptr);
   EXPECT_EQ(&catalog.tables(), &database.tables);
}

TEST(Catalog, findsATableAndAViewOfTheSameNameSeparately) {
   // The definition expander gives the table precedence
   const auto database = makeDatabase(R"json({"name": "data", "query": "view_definitions"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(catalog.findTable("data"), database.tables.at(TableName{"data"}));
   EXPECT_EQ(viewQuery(catalog.findView("data")), "view_definitions");
}

TEST(Catalog, withViewAddsOrReplacesAView) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto with_new = catalog.withView("w", "v");
   EXPECT_EQ(viewQuery(with_new.findView("w")), "v");
   EXPECT_EQ(viewQuery(with_new.findView("v")), "data");

   const auto with_replaced = catalog.withView("v", "data.filter(key = 'a')");
   EXPECT_EQ(viewQuery(with_replaced.findView("v")), "data.filter(key = 'a')");

   // The original catalog is unchanged
   EXPECT_EQ(viewQuery(catalog.findView("v")), "data");
   EXPECT_EQ(catalog.findView("w"), nullptr);
}

TEST(Catalog, keepsTheQueryOfAViewThatDoesNotParse) {
   // The definition expander parses a view's query when a query uses the view
   const auto database = makeDatabase(R"json({"name": "broken", "query": "data.filter("}
{"name": "good", "query": "data"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(viewQuery(catalog.findView("broken")), "data.filter(");
   EXPECT_EQ(viewQuery(catalog.findView("good")), "data");
   EXPECT_EQ(viewQuery(catalog.withView("good", "data.").findView("good")), "data.");
}

TEST(Catalog, firstOfSeveralRowsWithTheSameNameDefinesTheView) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": "v", "query": "data.filter(key = 'a')"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(viewQuery(catalog.findView("v")), "data");
}

TEST(Catalog, ignoresRowsWithANullNameOrQuery) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": null, "query": "data"}
{"name": "w", "query": null}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(viewQuery(catalog.findView("v")), "data");
   EXPECT_EQ(catalog.findView("w"), nullptr);
}

TEST(Catalog, databaseWithoutTheViewDefinitionsTableHasNoViews) {
   auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   database.tables.erase(TableName{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}});
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(catalog.findView("v"), nullptr);
   EXPECT_NE(catalog.findTable("data"), nullptr);
}

TEST(Catalog, viewDefinitionsTableWithOtherColumnsHasNoViews) {
   auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   executeWrite(
      database,
      "createTable(other, {key := string, name := int, query := string}, primaryKey := key)"
   );
   executeWrite(database, "table({{key := 'v', name := 1, query := 'data'}}).insertInto(other)");
   database.tables[TableName{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}}] =
      database.tables.at(TableName{"other"});
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(catalog.findView("v"), nullptr);
   // Then it is an ordinary table, which write statements may change
   EXPECT_TRUE(catalog.findWritableTable("view_definitions").has_value());
}

TEST(Catalog, findsWritableTables) {
   rhydb::Database database;
   executeWrite(database, "createTable(data, {key := string}, primaryKey := key)");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto table = catalog.findWritableTable("data");
   ASSERT_TRUE(table.has_value());
   EXPECT_EQ(*table, database.tables.at(TableName{"data"}));
}

TEST(Catalog, reportsAMissingWritableTable) {
   const rhydb::Database database;
   const auto catalog = Catalog::fromTables(database.tables);

   const auto table = catalog.findWritableTable("missing");
   ASSERT_FALSE(table.has_value());
   EXPECT_EQ(table.error(), "table 'missing' not found in database");
}

TEST(Catalog, viewsAreNotWritable) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto table = catalog.findWritableTable("v");
   ASSERT_FALSE(table.has_value());
   EXPECT_EQ(table.error(), "'v' is a view, not a table");
}

TEST(Catalog, theViewDefinitionsTableIsNotWritable) {
   const rhydb::Database database;
   const auto catalog = Catalog::fromTables(database.tables);

   const auto table = catalog.findWritableTable("view_definitions");
   ASSERT_FALSE(table.has_value());
   EXPECT_EQ(
      table.error(),
      "the table 'view_definitions' can only be changed with createView() and dropView()"
   );
}

TEST(Catalog, aViewShadowsATableOfTheSameNameForWrites) {
   // findTable may return the materialization of a view under its name (#1818)
   const auto database = makeDatabase(R"json({"name": "data", "query": "view_definitions"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto table = catalog.findWritableTable("data");
   ASSERT_FALSE(table.has_value());
   EXPECT_EQ(table.error(), "'data' is a view, not a table");
}
