#include "rhydb/query_engine/saneql/ast_to_query.h"

#include <map>
#include <memory>

#include <gtest/gtest.h>

#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/operators/unresolved_phylo_subtree_node.h"
#include "rhydb/query_engine/saneql/parser.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::saneql::parseAndConvertToQueryTree;
using rhydb::query_engine::saneql::QueryContext;
namespace operators = rhydb::query_engine::operators;

namespace {

using rhydb::storage::Tables;

Tables makeTablesWithDefault() {
   using rhydb::schema::ColumnIdentifier;
   using rhydb::schema::DataType;
   using rhydb::storage::column::ColumnMetadata;
   using rhydb::storage::column::StringColumnMetadata;

   ColumnIdentifier primary_key{.name = "id", .type = DataType::STRING};
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> col_meta{
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
   };
   auto schema = std::make_shared<rhydb::schema::TableSchema>(std::move(col_meta), primary_key);
   Tables tables;
   const rhydb::schema::TableName table_name("data");
   tables[table_name] = std::make_shared<rhydb::storage::Table>(table_name, schema);
   return tables;
}

TEST(PhyloSubtree, contractUnaryNodesDefaultsToTrue) {
   auto tables = makeTablesWithDefault();
   auto node = parseAndConvertToQueryTree(
      "data.phyloSubtree(column:='id')", QueryContext{.catalog = Catalog::fromTables(tables)}
   );
   const auto* phylo = dynamic_cast<const operators::UnresolvedPhyloSubtreeNode*>(node.get());
   ASSERT_NE(phylo, nullptr);
   EXPECT_TRUE(phylo->contractUnaryNodes());
}

TEST(PhyloSubtree, contractUnaryNodesCanBeSetToFalse) {
   auto tables = makeTablesWithDefault();
   auto node = parseAndConvertToQueryTree(
      "data.phyloSubtree(column:='id', contractUnaryNodes:=false)",
      QueryContext{.catalog = Catalog::fromTables(tables)}
   );
   const auto* phylo = dynamic_cast<const operators::UnresolvedPhyloSubtreeNode*>(node.get());
   ASSERT_NE(phylo, nullptr);
   EXPECT_FALSE(phylo->contractUnaryNodes());
}

}  // namespace
