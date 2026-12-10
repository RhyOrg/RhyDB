#include "rhydb/query_engine/operators/count_filter_node.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <vector>

#include <arrow/acero/exec_plan.h>
#include <arrow/acero/options.h>
#include <arrow/builder.h>
#include <nlohmann/json.hpp>

#include "rhydb/common/bitmap.h"
#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/query_engine/exec_node/async_batch_producer.h"
#include "rhydb/query_engine/operators/compute_filter.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

CountFilterNode::CountFilterNode(
   std::shared_ptr<storage::Table> table,
   std::unique_ptr<scalar_expressions::ScalarExpression> filter,
   std::string output_name
)
    : table_(std::move(table)),
      filter_(std::move(filter)),
      output_name_(std::move(output_name)) {
   verifyColumnReferencesInDebugBuilds();
}

std::vector<schema::ColumnIdentifier> CountFilterNode::getOutputSchema() const {
   std::vector<schema::ColumnIdentifier> output_fields;
   output_fields.emplace_back(output_name_, schema::DataType::INT64);
   return output_fields;
}

void CountFilterNode::verifyColumnReferences() const {
   verifyColumnsProvided(*this, *filter_, filterableColumns(*table_));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
arrow::Result<arrow::acero::ExecNode*> CountFilterNode::addToExecPlan(
   arrow::acero::ExecPlan& plan,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& /*tables*/,
   const config::QueryOptions& /*query_options*/
) const {
   auto compiled_filter = compileFilter(filter_, table_);

   exec_node::BatchProducer producer =
      [compiled_filter,
       already_produced = false] mutable -> arrow::Result<std::optional<arrow::ExecBatch>> {
      if (already_produced) {
         return std::nullopt;
      }
      already_produced = true;

      const Bitmap filter_bitmap = compiled_filter->evaluate();

      auto result_count = static_cast<int64_t>(filter_bitmap.cardinality());

      arrow::Int64Builder result_builder{};
      ARROW_RETURN_NOT_OK(result_builder.Append(result_count));
      arrow::Datum datum;
      ARROW_ASSIGN_OR_RAISE(datum, result_builder.Finish());
      ARROW_ASSIGN_OR_RAISE(
         std::optional<arrow::ExecBatch> result, arrow::ExecBatch::Make({datum})
      );
      return result;
   };

   const std::vector<schema::ColumnIdentifier> output_schema = getOutputSchema();

   const arrow::acero::SourceNodeOptions options{
      exec_node::columnsToArrowSchema(output_schema),
      exec_node::makeAsyncBatchGenerator(plan, std::move(producer)),
      arrow::Ordering::Implicit(),
   };
   return arrow::acero::MakeExecNode("source", &plan, {}, options);
}

nlohmann::json CountFilterNode::toJson() const {
   return {
      {"type", nodeKindToString(kind())},
      {"table", table_->logTable()},
      {"filter", filter_->toString()},
      {"output_name", output_name_},
   };
}

}  // namespace rhydb::query_engine::operators
