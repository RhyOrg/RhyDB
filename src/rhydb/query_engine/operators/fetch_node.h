#pragma once

#include <cstdint>
#include <map>
#include <optional>
#include <string_view>
#include <vector>

#include <arrow/result.h>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

class FetchNode final : public UnaryNode {
  public:
   FetchNode(QueryNodePtr child, std::optional<uint32_t> count, std::optional<uint32_t> offset);

   [[nodiscard]] std::optional<uint32_t> count() const { return count_; }
   [[nodiscard]] std::optional<uint32_t> offset() const { return offset_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override;

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override { return NodeKind::FETCH; }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   // A fetch only limits rows and references no column
   void verifyColumnReferences() const override {}

   std::optional<uint32_t> count_;
   std::optional<uint32_t> offset_;
};

}  // namespace rhydb::query_engine::operators
