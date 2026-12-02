#include "rhydb/query_engine/operators/table_scan_node.h"

#include <nlohmann/json.hpp>

#include "rhydb/query_engine/exec_node/table_scan.h"
#include "rhydb/query_engine/operators/compute_filter.h"

namespace rhydb::query_engine::operators {

TableScanNode::TableScanNode(
   std::shared_ptr<storage::Table> table,
   std::unique_ptr<scalar_expressions::ScalarExpression> filter,
   std::vector<schema::ColumnIdentifier> fields
)
    : table_(std::move(table)),
      filter_(std::move(filter)),
      fields_(std::move(fields)) {
   verifyColumnReferencesInDebugBuilds();
}

std::vector<schema::ColumnIdentifier> TableScanNode::getOutputSchema() const {
   return fields_;
}

void TableScanNode::verifyColumnReferences() const {
   verifyColumnsProvided(*this, fields_, table_->schema->getColumnIdentifiers());
   verifyColumnsProvided(*this, *filter_, filterableColumns(*table_));
}

arrow::Result<arrow::acero::ExecNode*> TableScanNode::addToExecPlan(
   arrow::acero::ExecPlan& plan,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& /*tables*/,
   const config::QueryOptions& query_options
) const {
   auto compiled_filter = compileFilter(filter_, table_);

   return exec_node::makeTableScan(
      &plan, fields_, compiled_filter, table_, query_options.materialization_cutoff
   );
}

nlohmann::json TableScanNode::toJson() const {
   return {
      {"type", nodeKindToString(kind())},
      {"table", table_->logTable()},
      {"filter", filter_->toString()},
      {"fields", columnsToJson(fields_)},
   };
}

}  // namespace rhydb::query_engine::operators
