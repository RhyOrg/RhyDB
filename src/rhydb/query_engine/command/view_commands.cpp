#include "rhydb/query_engine/command/view_commands.h"

#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>

#include <arrow/scalar.h>

#include "rhydb/common/bitmap.h"
#include "rhydb/common/panic.h"
#include "rhydb/common/timestamp.h"
#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/rhyql/ast.h"
#include "rhydb/query_engine/rhyql/ast_to_query.h"
#include "rhydb/query_engine/rhyql/function_registry.h"
#include "rhydb/query_engine/rhyql/parser.h"
#include "rhydb/query_engine/view_definitions_table.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::command {

namespace {

/// The built-in view definitions table, which a database created before views may lack or have a
/// table of that name in place of.
std::shared_ptr<storage::Table> getViewDefinitionsTable(
   const Database& database,
   std::string_view statement
) {
   auto table = findViewDefinitionsTable(database.tables);
   CHECK_RHYDB_QUERY(
      table != nullptr,
      "{}(): the database has no view definitions table '{}' with the string columns '{}' and '{}'",
      statement,
      schema::VIEW_DEFINITIONS_TABLE_NAME,
      schema::VIEW_DEFINITIONS_NAME_COLUMN,
      schema::VIEW_DEFINITIONS_QUERY_COLUMN
   );
   return table;
}

/// The `query` argument of the `createView` statement `statement`, printed without the expansion
/// of the standard library, so that its calls are kept and resolved when the view is used. The
/// statement must not define `let`s, as the query could refer to them. Re-parsing the statement is
/// a stopgap until a lossless syntax tree keeps the source of each argument (#1999).
std::string printQueryArgument(const rhyql::BoundArguments& args, std::string_view statement) {
   const auto program = rhyql::Parser(statement).parseProgram();
   CHECK_RHYDB_QUERY(
      program.definitions.empty(),
      "{}(): the statement must not define `let`s; a view's query can only use the standard "
      "library, tables and other views",
      args.functionName()
   );
   const auto* call = std::get_if<rhyql::ast::FunctionCall>(&program.body->value);
   CHECK_RHYDB_QUERY(
      call != nullptr && call->function_name == args.functionName(),
      "{}(): the statement must be a call of {}()",
      args.functionName(),
      args.functionName()
   );
   const auto* entry = WriteStatementRegistry::instance().findStatement(call->function_name);
   RHYDB_ASSERT(entry != nullptr);
   const auto written_args = rhyql::bindArguments(
      call->function_name, entry->signature, call->positional_arguments, call->named_arguments
   );
   return written_args.at("query").toSource();
}

}  // namespace

WriteCommandPtr buildCreateView(
   const rhyql::BoundArguments& args,
   const rhyql::QueryContext& context,
   std::string_view statement
) {
   const auto& view = args.at("view");
   CHECK_RHYDB_QUERY(
      std::holds_alternative<rhyql::ast::Identifier>(view.value),
      "createView(): the view must be a name, e.g. `swiss` in `createView(swiss, <query>)` or "
      "`swiss.createView(<query>)`, but got '{}'",
      view.toString()
   );
   auto view_name = std::get<rhyql::ast::Identifier>(view.value).name;
   auto query_source = printQueryArgument(args, statement);
   const auto* replace = args.get("replace");
   return std::make_unique<CreateViewCommand>(
      std::move(view_name),
      std::move(query_source),
      replace != nullptr && rhyql::ast::extractBoolLiteral(*replace),
      context.start_time
   );
}

WriteCommandPtr buildDropView(
   const rhyql::BoundArguments& args,
   const rhyql::QueryContext& /*context*/,
   std::string_view /*statement*/
) {
   return std::make_unique<DropViewCommand>(rhyql::ast::extractIdentifierName(args.at("view")));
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
   // The view is looked up first, as findTable may return the materialization of a view under its
   // name (#1818)
   const bool exists = catalog.findView(view_name_) != nullptr;
   CHECK_RHYDB_QUERY(
      exists || catalog.findTable(view_name_) == nullptr,
      "createView(): a table named '{}' already exists",
      view_name_
   );
   const auto view_definitions = getViewDefinitionsTable(database, "createView");
   CHECK_RHYDB_QUERY(
      replace_ || !exists,
      "createView(): a view named '{}' already exists, use `replace := true` to replace it",
      view_name_
   );

   // Before anything is changed, so that an invalid query leaves the database unchanged. The view
   // is converted as a query that uses it sees it, in place of the view it replaces, so that a
   // cycle through other views is detected.
   const auto catalog_with_view = catalog.withView(view_name_, query_source_);
   std::ignore = rhyql::parseAndConvertToQueryTree(
      rhyql::ast::quoteIdentifier(view_name_),
      rhyql::QueryContext{.catalog = catalog_with_view, .start_time = start_time_}
   );

   // The new definition is appended before the replaced one is deleted, so that the view is kept
   // if the append fails. Appending keeps the row ids of the replaced definition valid.
   const Bitmap replaced_rows = findViewDefinitionRows(*view_definitions, view_name_);
   appendViewDefinition(view_definitions, view_name_, query_source_);
   if (!replaced_rows.isEmpty()) {
      view_definitions->deleteRows(replaced_rows);
   }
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
   CHECK_RHYDB_QUERY(
      Catalog::fromTables(database.tables).findView(view_name_) != nullptr,
      "dropView(): there is no view named '{}'",
      view_name_
   );
   view_definitions->deleteRows(findViewDefinitionRows(*view_definitions, view_name_));
   database.updateDataVersion();

   return makeWriteSummary("droppedView", std::make_shared<arrow::LargeStringScalar>(view_name_));
}

}  // namespace rhydb::query_engine::command
