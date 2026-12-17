#include "rhydb/query_engine/command/view_commands.h"

#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <arrow/scalar.h>
#include <nlohmann/json.hpp>

#include "rhydb/append/ndjson_line_reader.h"
#include "rhydb/append/table_inserter.h"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/panic.h"
#include "rhydb/common/timestamp.h"
#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/query_engine/saneql/ast_to_query.h"
#include "rhydb/query_engine/saneql/function_registry.h"
#include "rhydb/query_engine/saneql/parser.h"
#include "rhydb/query_engine/scalar_expressions/string_in_set.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::command {

namespace {

/// The built-in view definitions table, which a database created before views may lack or have a
/// table of that name in place of.
std::shared_ptr<storage::Table> getViewDefinitionsTable(
   const Database& database,
   std::string_view statement
) {
   const auto table =
      database.tables.find(schema::TableName{std::string{schema::VIEW_DEFINITIONS_TABLE_NAME}});
   CHECK_RHYDB_QUERY(
      table != database.tables.end() &&
         table->second->hasColumn<storage::column::StringColumn>(
            std::string{schema::VIEW_DEFINITIONS_NAME_COLUMN}
         ) &&
         table->second->hasColumn<storage::column::StringColumn>(
            std::string{schema::VIEW_DEFINITIONS_QUERY_COLUMN}
         ),
      "{}(): the database has no view definitions table '{}' with the string columns '{}' and '{}'",
      statement,
      schema::VIEW_DEFINITIONS_TABLE_NAME,
      schema::VIEW_DEFINITIONS_NAME_COLUMN,
      schema::VIEW_DEFINITIONS_QUERY_COLUMN
   );
   return table->second;
}

/// Removes the definition of the view `view_name` from `view_definitions`.
void deleteViewDefinition(storage::Table& view_definitions, const std::string& view_name) {
   const scalar_expressions::StringInSet predicate{
      schema::ColumnIdentifier{
         .name = std::string{schema::VIEW_DEFINITIONS_NAME_COLUMN},
         .type = schema::DataType::STRING,
      },
      {view_name},
   };
   const Bitmap row_ids =
      predicate
         .rewrite(view_definitions, scalar_expressions::ScalarExpression::AmbiguityMode::NONE)
         ->compile(view_definitions, /*with_null_rows=*/false)
         ->evaluate();
   view_definitions.deleteRows(row_ids);
}

void insertViewDefinition(
   const std::shared_ptr<storage::Table>& view_definitions,
   const std::string& view_name,
   const std::string& query_source
) {
   const nlohmann::json row{
      {schema::VIEW_DEFINITIONS_NAME_COLUMN, view_name},
      {schema::VIEW_DEFINITIONS_QUERY_COLUMN, query_source},
   };
   std::stringstream ndjson{row.dump() + "\n"};
   append::NdjsonLineReader reader{ndjson};
   std::ignore = append::appendDataToTable(view_definitions, reader);
}

/// The `query` argument of the `createView` statement `statement`, printed without the expansion
/// of the standard library, so that its calls are kept and resolved when the view is used. The
/// statement must not define `let`s, as the query could refer to them.
std::string printQueryArgument(const saneql::BoundArguments& args, std::string_view statement) {
   const auto program = saneql::Parser(statement).parseProgram();
   CHECK_RHYDB_QUERY(
      program.definitions.empty(),
      "{}(): the statement must not define `let`s; a view's query can only use the standard "
      "library, tables and other views",
      args.functionName()
   );
   const auto* call = std::get_if<saneql::ast::FunctionCall>(&program.body->value);
   CHECK_RHYDB_QUERY(
      call != nullptr && call->function_name == args.functionName(),
      "{}(): the statement must be a call of {}()",
      args.functionName(),
      args.functionName()
   );
   const auto* entry = WriteStatementRegistry::instance().findStatement(call->function_name);
   RHYDB_ASSERT(entry != nullptr);
   const auto written_args = saneql::bindArguments(
      call->function_name, entry->signature, call->positional_arguments, call->named_arguments
   );
   return written_args.at("query").toSource();
}

}  // namespace

std::vector<std::pair<std::string, std::string>> findUnparsableViews(const Catalog& catalog) {
   std::vector<std::pair<std::string, std::string>> result;
   for (const auto& view : catalog.views()) {
      if (!view.definition.has_value()) {
         result.emplace_back(view.name, view.definition.error());
      }
   }
   return result;
}

WriteCommandPtr buildCreateView(
   const saneql::BoundArguments& args,
   const saneql::QueryContext& context,
   std::string_view statement
) {
   const auto& view = args.at("view");
   CHECK_RHYDB_QUERY(
      std::holds_alternative<saneql::ast::Identifier>(view.value),
      "createView(): the view must be a name, e.g. `swiss` in `createView(swiss, <query>)` or "
      "`swiss.createView(<query>)`, but got '{}'",
      view.toString()
   );
   auto view_name = std::get<saneql::ast::Identifier>(view.value).name;
   auto query_source = printQueryArgument(args, statement);
   const auto* replace = args.get("replace");
   return std::make_unique<CreateViewCommand>(
      std::move(view_name),
      std::move(query_source),
      replace != nullptr && saneql::ast::extractBoolLiteral(*replace),
      context.start_time
   );
}

WriteCommandPtr buildDropView(
   const saneql::BoundArguments& args,
   const saneql::QueryContext& /*context*/,
   std::string_view /*statement*/
) {
   return std::make_unique<DropViewCommand>(saneql::ast::extractIdentifierName(args.at("view")));
}

CreateViewCommand::CreateViewCommand(
   std::string view_name,
   std::string query_source,
   bool replace,
   common::Timestamp start_time
)
    : view_name_(std::move(view_name)),
      query_source_(std::move(query_source)),
      replace_(replace),
      start_time_(start_time) {}

arrow::Result<std::shared_ptr<arrow::Table>> CreateViewCommand::execute(
   Database& database,
   const config::QueryOptions& /*query_options*/,
   std::string_view /*request_id*/
) {
   // Views and tables share a namespace, so a view name follows the rules of table names
   const auto valid_name = Database::validateTableName(view_name_);
   CHECK_RHYDB_QUERY(valid_name.has_value(), "createView(): {}", valid_name.error());
   const auto catalog = Catalog::fromTables(database.tables);
   const auto existing = catalog.find(view_name_);
   CHECK_RHYDB_QUERY(
      !existing.has_value() || std::holds_alternative<ViewDefinition>(*existing),
      "createView(): a table named '{}' already exists",
      view_name_
   );
   const auto view_definitions = getViewDefinitionsTable(database, "createView");
   const bool exists = existing.has_value();
   CHECK_RHYDB_QUERY(
      replace_ || !exists,
      "createView(): a view named '{}' already exists, use `replace := true` to replace it",
      view_name_
   );

   // Before anything is changed, so that an invalid query leaves the database unchanged. The view
   // is converted as a query that uses it sees it, in place of the view it replaces, so that a
   // cycle through other views is detected.
   const saneql::ast::Expression view_reference{
      .value = saneql::ast::Identifier{.name = view_name_},
      .location = {},
      .depth = 1,
      .expanded_from = {},
   };
   const auto catalog_with_view = catalog.withView(view_name_, query_source_);
   std::ignore = saneql::convertToQueryTree(
      view_reference, saneql::QueryContext{.catalog = catalog_with_view, .start_time = start_time_}
   );

   if (exists) {
      deleteViewDefinition(*view_definitions, view_name_);
   }
   insertViewDefinition(view_definitions, view_name_, query_source_);
   database.updateDataVersion();

   return makeWriteSummary("createdView", std::make_shared<arrow::LargeStringScalar>(view_name_));
}

DropViewCommand::DropViewCommand(std::string view_name)
    : view_name_(std::move(view_name)) {}

arrow::Result<std::shared_ptr<arrow::Table>> DropViewCommand::execute(
   Database& database,
   const config::QueryOptions& /*query_options*/,
   std::string_view /*request_id*/
) {
   const auto view_definitions = getViewDefinitionsTable(database, "dropView");
   const auto existing = Catalog::fromTables(database.tables).find(view_name_);
   CHECK_RHYDB_QUERY(
      existing.has_value() && std::holds_alternative<ViewDefinition>(*existing),
      "dropView(): there is no view named '{}'",
      view_name_
   );
   deleteViewDefinition(*view_definitions, view_name_);
   database.updateDataVersion();

   return makeWriteSummary("droppedView", std::make_shared<arrow::LargeStringScalar>(view_name_));
}

}  // namespace rhydb::query_engine::command
