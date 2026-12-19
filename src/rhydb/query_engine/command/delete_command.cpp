#include "rhydb/query_engine/command/delete_command.h"

#include <cstdint>
#include <memory>
#include <utility>

#include <arrow/scalar.h>

#include "rhydb/common/bitmap.h"
#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::command {

WriteCommandPtr buildDelete(
   const saneql::BoundArguments& args,
   const saneql::QueryContext& context,
   std::string_view /*statement*/
) {
   const auto table_name = saneql::ast::extractIdentifierName(args.at("table"));
   auto table = context.catalog.findWritableTable(table_name);
   CHECK_RHYDB_QUERY(table.has_value(), "delete(): {}", table.error());
   auto predicate = buildWherePredicate(args, *table, context);
   return std::make_unique<DeleteCommand>(std::move(*table), std::move(predicate));
}

DeleteCommand::DeleteCommand(
   std::shared_ptr<storage::Table> table,
   std::unique_ptr<scalar_expressions::ScalarExpression> predicate
)
    : table_(std::move(table)),
      predicate_(std::move(predicate)) {}

// Not thread-safe: the rows are removed in place, so the deletion must not run concurrently with
// other queries against the same table.
arrow::Result<std::shared_ptr<arrow::Table>> DeleteCommand::execute(
   Database& database,
   const config::QueryOptions& /*query_options*/,
   std::string_view /*request_id*/
) {
   const Bitmap row_ids =
      predicate_->rewrite(*table_, scalar_expressions::ScalarExpression::AmbiguityMode::NONE)
         ->compile(*table_, /*with_null_rows=*/false)
         ->evaluate();

   // `row_ids` may view into the columns that the deletion changes, so it is not used afterwards
   const auto num_deleted_rows = static_cast<int64_t>(row_ids.cardinality());
   table_->deleteRows(row_ids);
   database.updateDataVersion();

   return makeWriteSummary("deletedRows", arrow::MakeScalar(num_deleted_rows));
}

}  // namespace rhydb::query_engine::command
