#pragma once

#include <map>
#include <memory>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Selects specific columns from its child's output.
/// Can be eliminated during pushdown before query plan generation
class ProjectNode final : public UnaryNode {
  public:
   ProjectNode(QueryNodePtr child, std::vector<schema::ColumnIdentifier> fields);

   [[nodiscard]] const std::vector<schema::ColumnIdentifier>& fields() const { return fields_; }

   void setFields(std::vector<schema::ColumnIdentifier> fields) {
      fields_ = std::move(fields);
      verifyColumnReferencesInDebugBuilds();
   }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::PROJECT; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::vector<schema::ColumnIdentifier> fields_;
};

}  // namespace rhydb::query_engine::operators
