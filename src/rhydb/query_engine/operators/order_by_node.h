#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/order_by_field.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Sorts output rows by the specified fields.
class OrderByNode final : public UnaryNode {
  public:
   OrderByNode(
      QueryNodePtr child,
      std::vector<OrderByField> fields,
      std::optional<uint32_t> randomize_seed
   );

   [[nodiscard]] const std::vector<OrderByField>& fields() const { return fields_; }
   [[nodiscard]] std::optional<uint32_t> randomizeSeed() const { return randomize_seed_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::ORDER_BY; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::vector<OrderByField> fields_;
   std::optional<uint32_t> randomize_seed_;
};

}  // namespace rhydb::query_engine::operators
