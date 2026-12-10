#pragma once

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

// TODO(#1231) extend with avg
enum class AggregateFunction : uint8_t { COUNT, SUM, MIN, MAX };

std::string_view displayName(AggregateFunction aggregate);

struct AggregateDefinition {
   std::string output_name;
   AggregateFunction function;
   std::optional<schema::ColumnIdentifier> source_column;
};

class AggregateNode final : public UnaryNode {
  public:
   AggregateNode(
      QueryNodePtr child,
      std::vector<schema::ColumnIdentifier> group_by_fields,
      std::vector<AggregateDefinition> aggregates
   );

   [[nodiscard]] const std::vector<schema::ColumnIdentifier>& groupByFields() const {
      return group_by_fields_;
   }
   [[nodiscard]] const std::vector<AggregateDefinition>& aggregates() const { return aggregates_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::AGGREGATE; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::vector<schema::ColumnIdentifier> group_by_fields_;
   std::vector<AggregateDefinition> aggregates_;
};

}  // namespace rhydb::query_engine::operators
