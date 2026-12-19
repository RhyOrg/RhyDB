#pragma once

#include <map>
#include <memory>
#include <string_view>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Leaf operator: scans a table applying a filter expression to produce matching rows.
class TableScanNode final : public QueryNode {
  public:
   TableScanNode(
      std::shared_ptr<storage::Table> table,
      std::unique_ptr<scalar_expressions::ScalarExpression> filter,
      std::vector<schema::ColumnIdentifier> fields
   );

   [[nodiscard]] const std::shared_ptr<storage::Table>& table() const { return table_; }
   [[nodiscard]] const scalar_expressions::ScalarExpression& filter() const { return *filter_; }
   [[nodiscard]] const std::vector<schema::ColumnIdentifier>& fields() const { return fields_; }

   void setFields(std::vector<schema::ColumnIdentifier> fields) {
      fields_ = std::move(fields);
      verifyColumnReferencesInDebugBuilds();
   }

   void setFilter(std::unique_ptr<scalar_expressions::ScalarExpression> filter) {
      filter_ = std::move(filter);
      verifyColumnReferencesInDebugBuilds();
   }

   /// Takes the filter out of this node, which may then only be given another one or be destroyed
   [[nodiscard]] std::unique_ptr<scalar_expressions::ScalarExpression> releaseFilter() {
      return std::move(filter_);
   }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::TABLE_SCAN; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::shared_ptr<storage::Table> table_;
   std::unique_ptr<scalar_expressions::ScalarExpression> filter_;
   std::vector<schema::ColumnIdentifier> fields_;
};

}  // namespace rhydb::query_engine::operators
