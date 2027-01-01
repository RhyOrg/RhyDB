#pragma once

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <variant>

#include <arrow/result.h>
#include <arrow/scalar.h>
#include <arrow/table.h>

#include "rhydb/config/runtime_config.h"
#include "rhydb/query_engine/exec_node/arrow_batch_sink.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/rhyql/function_registry.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"

namespace rhydb {
class Database;
}

namespace rhydb::storage {
class Table;
}

namespace rhydb::query_engine::command {

class WriteCommand {
  public:
   virtual ~WriteCommand() = default;

   /// Applies the command to `database`, mutating it, and returns its result as a table, which
   /// may span several batches. For the current commands this is a single-row summary of the
   /// effect (e.g. `{insertedRows: 42}`, see `makeWriteSummary`). Consuming: a command is executed
   /// at most once. `query_options` are the same options that the read endpoint uses, so a command
   /// that plans a query executes it with the configured materialization behaviour.
   [[nodiscard]] virtual arrow::Result<std::shared_ptr<arrow::Table>> execute(
      Database& database,
      const config::QueryOptions& query_options,
      std::string_view request_id
   ) = 0;
};

using WriteCommandPtr = std::unique_ptr<WriteCommand>;

/// Builds the summary a write command returns: a single row with the single column `name` holding
/// `value`.
[[nodiscard]] arrow::Result<std::shared_ptr<arrow::Table>> makeWriteSummary(
   const std::string& name,
   const std::shared_ptr<arrow::Scalar>& value
);

/// Converts the optional `where` argument of a write statement into a filter predicate over the
/// columns of `table`, as `filter(...)` sees them. Without `where` the predicate matches every row,
/// as in SQL.
[[nodiscard]] std::unique_ptr<scalar_expressions::ScalarExpression> buildWherePredicate(
   const rhyql::BoundArguments& args,
   const std::shared_ptr<storage::Table>& table,
   const rhyql::QueryContext& context
);

/// Writes the result of a write command to `output_sink`, batch by batch, and finishes the sink.
[[nodiscard]] arrow::Status writeToSink(
   const arrow::Table& write_result,
   exec_node::ArrowBatchSink& output_sink
);

using Request = std::variant<operators::QueryNodePtr, WriteCommandPtr>;

/// Builds the command of a write statement from its arguments, which are bound to the statement
/// after the expansion of all definitions. `statement` is the request text, for a statement that
/// needs (part of) it before that expansion. It is a stopgap until a lossless syntax tree keeps
/// the source of each argument (#1999).
using WriteStatementHandler = std::function<WriteCommandPtr(
   const rhyql::BoundArguments& args,
   const rhyql::QueryContext& context,
   std::string_view statement
)>;

class WriteStatementRegistry {
  public:
   struct Entry {
      rhyql::FunctionSignature signature;
      WriteStatementHandler handler;
   };

   WriteStatementRegistry();

   void registerStatement(
      std::string name,
      rhyql::FunctionSignature signature,
      WriteStatementHandler handler
   );

   [[nodiscard]] const Entry* findStatement(const std::string& name) const;

   /// The statements, by name, for the tests that check the signatures
   [[nodiscard]] const std::map<std::string, Entry>& entries() const { return entries_; }

   [[nodiscard]] static WriteStatementRegistry& instance();

  private:
   std::map<std::string, Entry> entries_;
};

/// Parses `query_string` and classifies it: if its root names a registered write statement, returns
/// the built WriteCommand; otherwise converts it to a read QueryNode tree. Throws
/// IllegalQueryException / ParseException for malformed input
Request parseRequest(std::string_view query_string, const rhyql::QueryContext& context);

}  // namespace rhydb::query_engine::command
