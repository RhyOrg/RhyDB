#pragma once

#include <map>
#include <string>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Appends a column holding the 1-based position of each row in its input, so that subsequent
/// operators can reference the row number. The rows are numbered densely in input order; the
/// numbering is fixed at this point in the pipeline and is not changed by later operators.
class WithOrdinalityNode final : public UnaryNode {
  public:
   WithOrdinalityNode(QueryNodePtr child, std::string column_name);

   [[nodiscard]] const std::string& columnName() const { return column_name_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::WITH_ORDINALITY; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   // The node only adds its ordinality column and references none of its input
   void verifyColumnReferences() const override {}

   std::string column_name_;
};

}  // namespace rhydb::query_engine::operators
