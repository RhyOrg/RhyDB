#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "rhydb/common/timestamp.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::saneql {

using storage::Tables;

/// The views whose queries are being converted, i.e. the views around the expression being
/// converted (see QueryContext::views_in_expansion).
struct ViewsInExpansion {
   /// The names of the views, the innermost last
   std::vector<std::string> names;
   /// The summed depth (ast::Expression::depth) of the queries of the views, which bounds the
   /// recursion of the conversion through nested views
   uint32_t depth = 0;
};

/// The state of one query while it is converted: the catalog, i.e. the relations (tables and views)
/// that the names of the query (e.g. the input of a pipeline or a subquery) resolve against, and
/// the time the query started. A handler that needs none of it ignores this.
/// Create one context per request and pass it down, so that all parts of the request (e.g.
/// subqueries) see the same start time.
struct QueryContext {
   const Catalog& catalog;
   /// Returned by every `currentTime()` call of the query
   common::Timestamp start_time = common::currentTimestamp();
   /// Bookkeeping of the expansion of views, so that a view that refers to itself is detected and
   /// the nesting of views is bounded: the binder pushes a view while it converts the view's query
   /// and pops it afterwards. It is mutable since handlers receive the context as const and pass it
   /// on unchanged. This is sound because the conversion of a request is a single-threaded,
   /// depth-first walk, so this is exactly the chain of views around the expression being
   /// converted.
   mutable ViewsInExpansion views_in_expansion;
};

struct ParameterDefinition {
   std::string name;
   bool required = true;
   /// If false, the parameter can only be filled via named argument syntax.
   bool positional = true;
};

struct FunctionSignature {
   std::vector<ParameterDefinition> parameters;
};

/// Result of binding a FunctionCall's arguments against a FunctionSignature.
class BoundArguments {
  public:
   BoundArguments(std::string function_name, std::map<std::string, const ast::Expression*> bound);

   /// Returns the expression for a required parameter. Throws if absent.
   [[nodiscard]] const ast::Expression& at(const std::string& name) const;

   /// Returns the expression for an optional parameter, or nullptr if absent.
   [[nodiscard]] const ast::Expression* get(const std::string& name) const;

   [[nodiscard]] bool has(const std::string& name) const;

   [[nodiscard]] const std::string& functionName() const;

   [[nodiscard]] std::optional<std::string> getOptionalString(const std::string& name) const;

   [[nodiscard]] std::optional<uint32_t> getOptionalUint32(const std::string& name) const;

  private:
   std::string function_name_;
   std::map<std::string, const ast::Expression*> bound_;
};

/// Match positional then named arguments against a signature.
/// Errors on: too many positional args (non-variadic), unknown named args,
/// duplicate bindings, missing required parameters.
BoundArguments bindArguments(
   const std::string& function_name,
   const FunctionSignature& signature,
   const std::vector<ast::PositionalArgument>& positional,
   const std::vector<ast::NamedArgument>& named
);

// --- Pipeline function registry ---

/// A pipeline handler converts its relational arguments (e.g. its input) with convertExpression.
using FunctionHandler =
   std::function<operators::QueryNodePtr(const BoundArguments& args, const QueryContext& context)>;

class FunctionRegistry {
  public:
   struct Entry {
      FunctionSignature signature;
      FunctionHandler handler;
   };

   FunctionRegistry();

   void registerFunction(std::string name, FunctionSignature signature, FunctionHandler handler);

   [[nodiscard]] const Entry* findFunction(const std::string& name) const;

   [[nodiscard]] static FunctionRegistry& instance();

  private:
   std::map<std::string, Entry> entries_;
};

// --- Scalar function registry ---

using ScalarExpressionPtr = std::unique_ptr<scalar_expressions::ScalarExpression>;

using ScalarFunctionHandler = std::function<ScalarExpressionPtr(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
)>;

class ScalarFunctionRegistry {
  public:
   struct Entry {
      FunctionSignature signature;
      ScalarFunctionHandler handler;
   };

   ScalarFunctionRegistry();

   void registerFunction(
      std::string name,
      FunctionSignature signature,
      ScalarFunctionHandler handler
   );

   [[nodiscard]] const Entry* findFunction(const std::string& name) const;

   [[nodiscard]] static ScalarFunctionRegistry& instance();

  private:
   std::map<std::string, Entry> entries_;
};

}  // namespace rhydb::query_engine::saneql
