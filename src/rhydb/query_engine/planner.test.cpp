#include "rhydb/query_engine/planner.h"

#include <map>
#include <memory>
#include <stdexcept>

#include <arrow/acero/exec_plan.h>
#include <arrow/result.h>
#include <arrow/status.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/config/runtime_config.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/operators/project_node.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/saneql/ast_to_query.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/column/column_metadata.h"
#include "rhydb/storage/column/sequence_column.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::Planner;
using rhydb::query_engine::saneql::QueryContext;
namespace operators = rhydb::query_engine::operators;

namespace {

class ErrorQueryNode final : public operators::QueryNode {
  public:
   [[nodiscard]] std::vector<rhydb::schema::ColumnIdentifier> getOutputSchema() const override {
      return {};
   }

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& /*plan*/,
      const std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>>& /*tables*/,
      const rhydb::config::QueryOptions& /*query_options*/
   ) const override {
      return arrow::Status::ExecutionError("induced test error");
   }

   [[nodiscard]] operators::NodeKind kind() const override {
      return operators::NodeKind::COUNT_FILTER;
   }

   [[nodiscard]] nlohmann::json toJson() const override { return {{"type", "ErrorQueryNode"}}; }
};

TEST(PlannerPlanQuery, arrowErrorThrows) {
   rhydb::config::QueryOptions options{.materialization_cutoff = 1024};
   auto node = std::make_unique<ErrorQueryNode>();
   EXPECT_THAT(
      [&]() { (void)Planner::planQuery(std::move(node), {}, options, "test"); },
      ThrowsMessage<std::runtime_error>(::testing::HasSubstr("Error when planning query execution"))
   );
}

std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>>
tablesWithSequenceColumnFirst() {
   using rhydb::AminoAcid;
   using rhydb::schema::ColumnIdentifier;
   using rhydb::schema::DataType;
   using rhydb::storage::column::ColumnMetadata;
   using rhydb::storage::column::SequenceColumnMetadata;
   using rhydb::storage::column::StringColumnMetadata;

   const ColumnIdentifier sequence{.name = "E", .type = DataType::aminoAcidSequence(1)};
   const ColumnIdentifier primary_key{.name = "id", .type = DataType::STRING};
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> col_meta{
      {
         sequence,
         std::make_shared<SequenceColumnMetadata<AminoAcid>>(
            sequence.name, std::vector<AminoAcid::Symbol>{AminoAcid::Symbol::A}
         ),
      },
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
   };
   auto schema = std::make_shared<rhydb::schema::TableSchema>(std::move(col_meta), primary_key);
   std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>> tables;
   tables[rhydb::schema::TableName::getDefault()] =
      std::make_shared<rhydb::storage::Table>(rhydb::schema::TableName::getDefault(), schema);
   return tables;
}

// A bare count(*) over a table whose first column is a sequence must still optimize to a
// CountFilterNode (reading the filter's cardinality), not stay an aggregate over the decompress
// map. Regression test for #1568.
TEST(PlannerOptimize, bareCountOverSequenceFirstTableBecomesCountFilter) {
   auto tables = tablesWithSequenceColumnFirst();
   auto node = rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      "data.group(by:={}, aggs:={n := count()})",
      QueryContext{.catalog = Catalog::fromTables(tables)}
   );

   auto optimized = Planner::optimize(std::move(node), "test");

   ASSERT_EQ(optimized->kind(), operators::NodeKind::COUNT_FILTER);
}

// Sorted, limited sequence requests as LAPIS sends them put the projection first. The decompression
// map must still end up above the sort and the limit, so that only the selected rows are
// decompressed instead of every row of the table.
TEST(PlannerOptimize, projectOrderByLimitDecompressesAfterTheLimit) {
   auto tables = tablesWithSequenceColumnFirst();
   auto node = rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      "data.filter(true).project({id, E}).order(by:={id}).limit(5)",
      QueryContext{.catalog = Catalog::fromTables(tables)}
   );

   auto optimized = Planner::optimize(std::move(node), "test");

   ASSERT_EQ(optimized->kind(), operators::NodeKind::PROJECT);
   const auto& project = dynamic_cast<const operators::ProjectNode&>(*optimized);
   ASSERT_EQ(project.child->kind(), operators::NodeKind::MAP);
   const auto& map = dynamic_cast<const operators::MapNode&>(*project.child);
   EXPECT_EQ(map.child->kind(), operators::NodeKind::ORDER_BY_WITH_LIMIT);
}

// An unsorted limit after the projection must likewise sit below the decompression map.
TEST(PlannerOptimize, projectLimitDecompressesAfterTheLimit) {
   auto tables = tablesWithSequenceColumnFirst();
   auto node = rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      "data.filter(true).project({id, E}).limit(5)",
      QueryContext{.catalog = Catalog::fromTables(tables)}
   );

   auto optimized = Planner::optimize(std::move(node), "test");

   ASSERT_EQ(optimized->kind(), operators::NodeKind::PROJECT);
   const auto& project = dynamic_cast<const operators::ProjectNode&>(*optimized);
   ASSERT_EQ(project.child->kind(), operators::NodeKind::MAP);
   const auto& map = dynamic_cast<const operators::MapNode&>(*project.child);
   EXPECT_EQ(map.child->kind(), operators::NodeKind::FETCH);
}

std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>>
tablesWithTwoStringColumns() {
   using rhydb::schema::ColumnIdentifier;
   using rhydb::schema::DataType;
   using rhydb::storage::column::ColumnMetadata;
   using rhydb::storage::column::StringColumnMetadata;

   const ColumnIdentifier primary_key{.name = "id", .type = DataType::STRING};
   const ColumnIdentifier country{.name = "country", .type = DataType::STRING};
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> col_meta{
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
      {country, std::make_shared<StringColumnMetadata>(country.name)},
   };
   auto schema = std::make_shared<rhydb::schema::TableSchema>(std::move(col_meta), primary_key);
   std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>> tables;
   tables[rhydb::schema::TableName::getDefault()] =
      std::make_shared<rhydb::storage::Table>(rhydb::schema::TableName::getDefault(), schema);
   return tables;
}

// A projection between the sort and the limit must not prevent the top-k rewrite.
TEST(PlannerOptimize, orderByProjectLimitBecomesTopK) {
   auto tables = tablesWithTwoStringColumns();
   auto node = rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      "data.order(by:={country}).project({id}).limit(5)",
      QueryContext{.catalog = Catalog::fromTables(tables)}
   );

   auto optimized = Planner::optimize(std::move(node), "test");

   ASSERT_EQ(optimized->kind(), operators::NodeKind::PROJECT);
   const auto& project = dynamic_cast<const operators::ProjectNode&>(*optimized);
   EXPECT_EQ(project.child->kind(), operators::NodeKind::ORDER_BY_WITH_LIMIT);
}

}  // namespace
