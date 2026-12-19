#include "rhydb/query_engine/catalog.h"

#include <memory>
#include <optional>
#include <sstream>
#include <string>
#include <tuple>
#include <variant>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rhydb/database.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/schema/builtin_tables.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::Relation;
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
   std::stringstream input{rows};
   database.appendData(TableName{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}}, input);
   return database;
}

std::shared_ptr<rhydb::storage::Table> asTable(const std::optional<Relation>& relation) {
   if (
      !relation.has_value() ||
      !std::holds_alternative<std::shared_ptr<rhydb::storage::Table>>(*relation)
   ) {
      return nullptr;
   }
   return std::get<std::shared_ptr<rhydb::storage::Table>>(*relation);
}

std::optional<std::string> viewQuery(const std::optional<Relation>& relation) {
   if (!relation.has_value() || !std::holds_alternative<ViewDefinition>(*relation)) {
      return std::nullopt;
   }
   return std::get<ViewDefinition>(*relation).query;
}

}  // namespace

TEST(Catalog, findsTablesAndTheViewsOfTheViewDefinitionsTable) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": "w", "query": "v.filter(key = 'a')"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(asTable(catalog.find("data")), database.tables.at(TableName{"data"}));
   EXPECT_EQ(viewQuery(catalog.find("v")), "data");
   EXPECT_EQ(viewQuery(catalog.find("w")), "v.filter(key = 'a')");
   EXPECT_EQ(std::get<ViewDefinition>(*catalog.find("w")).name, "w");
   EXPECT_FALSE(catalog.find("missing").has_value());
   EXPECT_EQ(&catalog.tables(), &database.tables);
   ASSERT_EQ(catalog.views().size(), 2);
   EXPECT_EQ(catalog.views().at(0).name, "v");
   EXPECT_EQ(catalog.views().at(1).name, "w");
}

TEST(Catalog, tableTakesPrecedenceOverAViewOfTheSameName) {
   const auto database = makeDatabase(R"json({"name": "data", "query": "view_definitions"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(asTable(catalog.find("data")), database.tables.at(TableName{"data"}));
}

TEST(Catalog, withViewAddsOrReplacesAView) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto with_new = catalog.withView("w", "v");
   EXPECT_EQ(viewQuery(with_new.find("w")), "v");
   EXPECT_EQ(viewQuery(with_new.find("v")), "data");

   const auto with_replaced = catalog.withView("v", "data.filter(key = 'a')");
   EXPECT_EQ(viewQuery(with_replaced.find("v")), "data.filter(key = 'a')");

   // The original catalog is unchanged
   EXPECT_EQ(viewQuery(catalog.find("v")), "data");
   EXPECT_FALSE(catalog.find("w").has_value());
}

TEST(Catalog, parsesEachViewIntoAParameterlessDefinition) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data.filter(key = 'a')"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto view = std::get<ViewDefinition>(*catalog.find("v"));
   ASSERT_TRUE(view.definition.has_value());
   const auto& definition = *view.definition.value();
   EXPECT_EQ(definition.name, "v");
   EXPECT_TRUE(definition.parameters.empty());
   EXPECT_EQ(definition.body->toSource(), view.query);
   // A copy of the catalog shares the parsed definitions
   const auto copy = catalog;  // NOLINT(performance-unnecessary-copy-initialization)
   EXPECT_EQ(std::get<ViewDefinition>(*copy.find("v")).definition.value(), view.definition.value());

   const auto with_view = catalog.withView("w", "v.filter(key = 'b')");
   const auto added = std::get<ViewDefinition>(*with_view.find("w"));
   ASSERT_TRUE(added.definition.has_value());
   EXPECT_EQ(added.definition.value()->name, "w");
}

TEST(Catalog, keepsTheErrorOfAViewThatDoesNotParse) {
   const auto database = makeDatabase(R"json({"name": "broken", "query": "data.filter("}
{"name": "good", "query": "data"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   const auto broken = std::get<ViewDefinition>(*catalog.find("broken"));
   EXPECT_EQ(broken.query, "data.filter(");
   ASSERT_FALSE(broken.definition.has_value());
   EXPECT_THAT(broken.definition.error(), ::testing::StartsWith("Parse error at "));
   EXPECT_TRUE(std::get<ViewDefinition>(*catalog.find("good")).definition.has_value());

   const auto with_broken = catalog.withView("good", "data.");
   EXPECT_FALSE(std::get<ViewDefinition>(*with_broken.find("good")).definition.has_value());
}

TEST(Catalog, firstOfSeveralRowsWithTheSameNameDefinesTheView) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": "v", "query": "data.filter(key = 'a')"}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(viewQuery(catalog.find("v")), "data");
   EXPECT_EQ(catalog.views().size(), 1);
}

TEST(Catalog, ignoresRowsWithANullNameOrQuery) {
   const auto database = makeDatabase(R"json({"name": "v", "query": "data"}
{"name": null, "query": "data"}
{"name": "w", "query": null}
)json");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(viewQuery(catalog.find("v")), "data");
   EXPECT_FALSE(catalog.find("w").has_value());
   EXPECT_EQ(catalog.views().size(), 1);
}

TEST(Catalog, databaseWithoutTheViewDefinitionsTableHasNoViews) {
   auto database = makeDatabase(R"json({"name": "v", "query": "data"}
)json");
   database.tables.erase(TableName{std::string{rhydb::schema::VIEW_DEFINITIONS_TABLE_NAME}});
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_FALSE(catalog.find("v").has_value());
   EXPECT_TRUE(catalog.views().empty());
   EXPECT_NE(asTable(catalog.find("data")), nullptr);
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

   EXPECT_FALSE(catalog.find("v").has_value());
   EXPECT_TRUE(catalog.views().empty());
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
