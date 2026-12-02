#pragma once

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Finds most recent common ancestor for matching rows.
class MostRecentCommonAncestorNode final : public QueryNode {
  public:
   MostRecentCommonAncestorNode(
      std::shared_ptr<storage::Table> table,
      std::unique_ptr<scalar_expressions::ScalarExpression> filter,
      std::string column_name,
      bool print_nodes_not_in_tree
   );

   [[nodiscard]] const std::shared_ptr<storage::Table>& table() const { return table_; }
   [[nodiscard]] const scalar_expressions::ScalarExpression& filter() const { return *filter_; }
   [[nodiscard]] const std::string& columnName() const { return column_name_; }
   [[nodiscard]] bool printNodesNotInTree() const { return print_nodes_not_in_tree_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::MOST_RECENT_COMMON_ANCESTOR; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::shared_ptr<storage::Table> table_;
   std::unique_ptr<scalar_expressions::ScalarExpression> filter_;
   std::string column_name_;
   bool print_nodes_not_in_tree_;
};

}  // namespace rhydb::query_engine::operators
