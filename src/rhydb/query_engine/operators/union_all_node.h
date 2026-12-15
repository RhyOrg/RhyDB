#pragma once

#include <map>
#include <memory>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Concatenates the output of two child pipelines (UNION ALL semantics).
/// Both children must produce compatible output schemas (same column names and types).
class UnionAllNode final : public BinaryNode {
  public:
   UnionAllNode(QueryNodePtr left, QueryNodePtr right);

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::UNION_ALL; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   // A union references no column
   void verifyColumnReferences() const override {}
};

}  // namespace rhydb::query_engine::operators
