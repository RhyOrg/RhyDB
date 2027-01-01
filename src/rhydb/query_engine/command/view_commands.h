#pragma once

#include <memory>
#include <string>
#include <string_view>

#include "rhydb/common/timestamp.h"
#include "rhydb/config/runtime_config.h"
#include "rhydb/query_engine/command/write_command.h"
#include "rhydb/query_engine/rhyql/ast.h"
#include "rhydb/query_engine/rhyql/function_registry.h"

namespace rhydb {
class Database;
}

namespace rhydb::query_engine::command {

/// Builds the command of a `createView` statement from its bound `view` and `replace` arguments
/// and its `query` argument in `statement`, which must not define `let`s, before the expansion of
/// the standard library.
[[nodiscard]] WriteCommandPtr buildCreateView(
   const rhyql::BoundArguments& args,
   const rhyql::QueryContext& context,
   std::string_view statement
);

/// Builds the command of a `dropView` statement from its bound `view` argument.
[[nodiscard]] WriteCommandPtr buildDropView(
   const rhyql::BoundArguments& args,
   const rhyql::QueryContext& context,
   std::string_view statement
);

/// `createView(<view>, <query>, replace := <bool>)`: stores `query`, printed as RhyQL with its
/// calls of the standard library kept, as the view `view` in the built-in view definitions table
/// (see view_definitions_table.h). The query is validated against the database in `execute`; the
/// name must not be taken by a table, nor by a view unless `replace` is true. A replaced view is
/// only deleted after the new definition was stored.
class CreateViewCommand : public WriteCommand {
   std::string view_name_;
   /// The query as printed by rhyql::ast::Expression::toSource(), which is stored
   std::string query_source_;
   bool replace_;
   /// The start time of the statement, with which the query is validated
   common::Timestamp start_time_;

  public:
   CreateViewCommand(
      std::string view_name,
      std::string query_source,
      bool replace,
      common::Timestamp start_time
   );

   [[nodiscard]] arrow::Result<std::shared_ptr<arrow::Table>> execute(
      Database& database,
      const config::QueryOptions& query_options,
      std::string_view request_id
   ) override;
};

/// `dropView(<view>)`: removes the view `view`. Views that use it are kept, and fail when they are
/// used.
class DropViewCommand : public WriteCommand {
   std::string view_name_;

  public:
   explicit DropViewCommand(std::string view_name);

   [[nodiscard]] arrow::Result<std::shared_ptr<arrow::Table>> execute(
      Database& database,
      const config::QueryOptions& query_options,
      std::string_view request_id
   ) override;
};

}  // namespace rhydb::query_engine::command
