#include "rhydb/query_engine/operators/with_ordinality_node.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <arrow/acero/exec_plan.h>
#include <arrow/acero/options.h>
#include <arrow/builder.h>
#include <arrow/compute/ordering.h>
#include <arrow/util/async_generator_fwd.h>
#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

#include "rhydb/common/size_constants.h"
#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/query_engine/exec_node/stop_forwarding_node.h"
#include "rhydb/schema/data_type.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::operators {

namespace {

// Copies `input_batch` and appends an int64 column holding `first_ordinal, first_ordinal + 1, ...`,
// one value per row.
arrow::Result<arrow::ExecBatch> appendOrdinalityColumn(
   const arrow::ExecBatch& input_batch,
   int64_t first_ordinal
) {
   const int64_t rows_in_batch = input_batch.length;

   arrow::Int64Builder ordinality_column_builder;
   ARROW_RETURN_NOT_OK(ordinality_column_builder.Reserve(rows_in_batch));
   for (int64_t i = 0; i < rows_in_batch; ++i) {
      ordinality_column_builder.UnsafeAppend(first_ordinal + i);
   }
   ARROW_ASSIGN_OR_RAISE(auto ordinality_column, ordinality_column_builder.Finish());

   auto output_columns = input_batch.values;
   output_columns.emplace_back(std::move(ordinality_column));
   ARROW_ASSIGN_OR_RAISE(auto output_batch, arrow::ExecBatch::Make(std::move(output_columns)));
   return output_batch;
}

// Wraps `sequenced_batches` in a generator that appends the ordinality column, numbering rows with
// a running counter that starts at 1 and continues across batches.
arrow::AsyncGenerator<std::optional<arrow::ExecBatch>> makeOrdinalityGenerator(
   arrow::AsyncGenerator<std::optional<arrow::ExecBatch>> sequenced_batches
) {
   int64_t next_ordinal = 1;
   return [sequenced_batches = std::move(sequenced_batches),
           next_ordinal] mutable -> arrow::Future<std::optional<arrow::ExecBatch>> {
      SPDLOG_TRACE("withOrdinality column projection awaits the next batch");
      // `next_ordinal` is a member of this (long-lived) generator closure, so capturing it by
      // reference into the continuation is safe: the closure outlives the future it returns.
      return sequenced_batches().Then(
         [&next_ordinal](
            std::optional<arrow::ExecBatch> maybe_input_batch
         ) mutable -> arrow::Result<std::optional<arrow::ExecBatch>> {
            if (!maybe_input_batch.has_value()) {
               return std::nullopt;
            }
            const auto& input_batch = maybe_input_batch.value();
            ARROW_ASSIGN_OR_RAISE(
               auto output_batch, appendOrdinalityColumn(input_batch, next_ordinal)
            );
            next_ordinal += input_batch.length;
            return output_batch;
         }
      );
   };
}

}  // namespace

WithOrdinalityNode::WithOrdinalityNode(QueryNodePtr child, std::string column_name)
    : UnaryNode(std::move(child)),
      column_name_(std::move(column_name)) {
   verifyColumnReferencesInDebugBuilds();
}

std::vector<schema::ColumnIdentifier> WithOrdinalityNode::getOutputSchema() const {
   auto output = child().getOutputSchema();
   output.push_back(
      schema::ColumnIdentifier{.name = column_name_, .type = schema::DataType::INT64}
   );
   return output;
}

arrow::Result<arrow::acero::ExecNode*> WithOrdinalityNode::addToExecPlan(
   arrow::acero::ExecPlan& plan,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
   const config::QueryOptions& query_options
) const {
   ARROW_ASSIGN_OR_RAISE(auto* child_node, child().addToExecPlan(plan, tables, query_options));

   // The ordinals number the rows in input order, so the output must be emitted in that order. We
   // route the batches through a sink/source bridge whose source re-declares an ordering: the
   // child's own ordering when it has one, and an implicit ordering otherwise (the rows still come
   // out in the order the bridge's generator produces them, which is the order they are numbered).
   const auto& child_ordering = child_node->ordering();
   auto output_ordering =
      child_ordering.is_unordered() ? arrow::Ordering::Implicit() : child_ordering;

   arrow::AsyncGenerator<std::optional<arrow::ExecBatch>> sequenced_batches;
   std::shared_ptr<arrow::Schema> input_schema;
   ARROW_ASSIGN_OR_RAISE(
      auto* sink_node,
      arrow::acero::MakeExecNode(
         "sink",
         &plan,
         {child_node},
         arrow::acero::SinkNodeOptions{
            &sequenced_batches,
            &input_schema,
            // Stream the full input through the bridge; apply backpressure so a slow consumer does
            // not let the whole input queue up in memory. Mirrors the final plan sink's limits.
            arrow::acero::BackpressureOptions{
               /*resume_if_below=*/common::S_16_KB,
               /*pause_if_above=*/common::S_64_MB,
            },
         }
      )
   );
   sink_node->SetLabel("input to withOrdinality column projection");

   auto output_schema_fields = input_schema->fields();
   output_schema_fields.emplace_back(
      std::make_shared<arrow::Field>(
         column_name_, exec_node::columnTypeToArrowType(schema::DataType::INT64)
      )
   );
   auto output_schema = arrow::schema(output_schema_fields);

   ARROW_ASSIGN_OR_RAISE(
      auto* source_node,
      arrow::acero::MakeExecNode(
         "source",
         &plan,
         {},
         arrow::acero::SourceNodeOptions{
            std::move(output_schema),
            makeOrdinalityGenerator(std::move(sequenced_batches)),
            std::move(output_ordering),
         }
      )
   );
   source_node->SetLabel("output of withOrdinality column projection");
   return exec_node::forwardStopToSink(plan, source_node, sink_node);
}

nlohmann::json WithOrdinalityNode::toJson() const {
   return nlohmann::json{
      {"type", nodeKindToString(kind())},
      {"child", child().toJson()},
      {"column", column_name_},
   };
}

}  // namespace rhydb::query_engine::operators
