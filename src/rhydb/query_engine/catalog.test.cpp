#include "rhydb/query_engine/catalog.h"

#include <string>
#include <tuple>

#include <gtest/gtest.h>

#include "rhydb/database.h"

using rhydb::query_engine::Catalog;
using rhydb::schema::TableName;

namespace {

void executeWrite(rhydb::Database& database, const std::string& statement) {
   std::ignore = database.executeWrite(statement, rhydb::config::QueryOptions{}, "test_request_id");
}

}  // namespace

TEST(Catalog, findsTheTablesOfTheDatabase) {
   rhydb::Database database;
   executeWrite(database, "createTable(data, {key := string}, primaryKey := key)");
   executeWrite(database, "createTable(other, {key := string}, primaryKey := key)");
   const auto catalog = Catalog::fromTables(database.tables);

   EXPECT_EQ(catalog.find("data"), database.tables.at(TableName{"data"}));
   EXPECT_EQ(catalog.find("other"), database.tables.at(TableName{"other"}));
   EXPECT_EQ(catalog.find("missing"), nullptr);
   EXPECT_EQ(&catalog.tables(), &database.tables);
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
