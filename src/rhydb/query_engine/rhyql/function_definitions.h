#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/rhyql/ast.h"
#include "rhydb/query_engine/rhyql/function_registry.h"

namespace rhydb::query_engine::rhyql {

using ast::ParameterType;

/// A definition: a function from expressions to an expression, which every call is replaced with
/// before the query is converted. This is a rewrite of the AST, so definitions add functions to the
/// language without adding anything to the query engine.
///
/// A definition is written in RhyQL with `let`:
///
///    let name(parameter type [:= default], ...) := body,
///    let name := body,
struct Definition {
   struct Parameter {
      std::string name;
      ParameterType type;
      /// The default value of an optional parameter, null if every call must bind it.
      const ast::Expression* default_value = nullptr;
   };

   std::string name;
   std::vector<Parameter> parameters;
   SourceLocation location;
   /// The `let` definition this was made from, which owns the body and the default values.
   std::shared_ptr<const ast::FunctionDefinition> source;

   [[nodiscard]] const ast::Expression& body() const { return *source->body; }
};

/// A scope of definitions. As in SaneQL, a definition only sees the definitions before it (so none
/// can be recursive), and it shadows builtin functions and the definitions of enclosing scopes of
/// the same name.
class FunctionDefinitions {
  public:
   explicit FunctionDefinitions(const FunctionDefinitions* parent = nullptr);

   /// Appends a `let` definition. Throws if this scope already defines its name or if a parameter
   /// name repeats. A default value is expanded and checked against its parameter at every call
   /// that omits the parameter, as it may refer to the parameters before it.
   void add(ast::FunctionDefinition definition);

   /// Parses `source`, a sequence of `let` definitions, and appends them.
   void addFromSource(std::string_view source);

   struct Lookup {
      const Definition* definition;
      /// The scope that holds `definition` and its position therein. The body of `definition` sees
      /// the definitions of `scope` before `index`, and those of the enclosing scopes.
      const FunctionDefinitions* scope;
      size_t index;
   };

   /// Looks up `name` among all definitions of this scope and then in the enclosing ones.
   [[nodiscard]] std::optional<Lookup> find(const std::string& name) const;

   /// Looks up `name` among the first `count` definitions of this scope (the last one wins) and
   /// then in the enclosing ones.
   [[nodiscard]] std::optional<Lookup> find(const std::string& name, size_t count) const;

  private:
   void checkNewName(const std::string& name, const SourceLocation& location) const;

   const FunctionDefinitions* parent_;
   std::vector<Definition> definitions_;
};

/// Bounds on the result of an expansion, which can be much larger than the query: a definition may
/// use a parameter several times, and each call is replaced with a body.
struct ExpansionLimits {
   /// The maximum number of calls of definitions nested in each other (through their bodies).
   size_t max_nested_calls = 100;
   /// The maximum depth (ast::Expression::depth) of the expanded expression.
   uint32_t max_depth = 200;
   /// The maximum number of nodes the expansion of calls may create.
   size_t max_created_nodes = 1'000'000;
};

/// Returns a copy of `expression` in which every call to a function of `definitions` is expanded,
/// transitively. Throws on a call that binds its arguments wrongly, or if the expansion exceeds
/// `limits`. This is a pure rewrite of the AST, which expands no view (see parseQuery).
[[nodiscard]] ast::ExpressionPtr expandFunctionDefinitions(
   const ast::Expression& expression,
   const FunctionDefinitions& definitions,
   const ExpansionLimits& limits = {}
);

/// Parses a query, which may start with its own `let` definitions, and expands all calls to these
/// and to the definitions of the standard library (see standard_library.h). Expands no view, so a
/// view name stays a name, which the binder rejects; use the overload with the catalog for queries
/// against a database.
[[nodiscard]] ast::ExpressionPtr parseQuery(std::string_view query);

/// Parses and expands a query as parseQuery(query), and also expands the views of `catalog`: a
/// name at a relation position, i.e. the query itself or an argument that `builtin_signature` marks
/// as a relation (ParameterDefinition::relation) or that binds to a `table` parameter of a
/// definition, refers to a binding, then to a definition without parameters, then to a table and
/// last to a view, which is replaced with its query. A name that a definition's body puts at a
/// relation position, bound to any parameter, refers to a table or view alike. The query of a view
/// is parsed when the view is expanded, once per call of parseQuery, and sees the standard
/// library, the tables and the views, but not the definitions of the query. Its nodes take the
/// location of the view's name and extend the origin of the name with the view
/// (ast::Expression::origin). Throws if a view's query does not parse, or if a view refers to
/// itself, directly or through other views. The expansion consults the database, so its result is
/// only valid against `catalog`. `builtin_signature` is passed in, rather than looked up here, so
/// that the expander does not depend on the registries of the builtin functions; queries pass
/// findBuiltinSignature (see ast_to_query.h).
[[nodiscard]] ast::ExpressionPtr parseQuery(
   std::string_view query,
   const Catalog& catalog,
   SignatureLookup builtin_signature
);

/// Parses and expands a predicate, which may start with its own `let` definitions, as
/// parseQuery(query, catalog, builtin_signature), except that the predicate itself is not at a
/// relation position.
[[nodiscard]] ast::ExpressionPtr parseFilter(
   std::string_view filter,
   const Catalog& catalog,
   SignatureLookup builtin_signature
);

/// An IllegalQueryException whose message already names the expansions (ast::Origin) it occurred
/// in, see withOriginInErrors.
class IllegalQueryInExpansionException : public IllegalQueryException {
  public:
   using IllegalQueryException::IllegalQueryException;
};

/// Throws `exception` with its message prefixed with `in <text> at <location>: ` for each link of
/// the chain `origin`, the outermost first, as an IllegalQueryInExpansionException.
[[noreturn]] void throwWithOrigin(
   const IllegalQueryException& exception,
   const ast::Origin& origin
);

/// Returns `function()`, the expansion or conversion of a node with the origin `origin`, null for a
/// node written in the query. An IllegalQueryException it throws names `origin` (see
/// throwWithOrigin), unless it already names the origin of a node within, so that an error names
/// the expansions of the innermost node with an origin that it occurred in, once, e.g.
/// `in view 'v' at 1:1: in f(...) at 1:1: ...`.
template <typename Function>
// NOLINTNEXTLINE(misc-no-recursion)
auto withOriginInErrors(const ast::OriginPtr& origin, const Function& function) {
   if (origin == nullptr) {
      return function();
   }
   try {
      return function();
   } catch (const IllegalQueryInExpansionException&) {
      throw;
   } catch (const IllegalQueryException& exception) {
      throwWithOrigin(exception, *origin);
   }
}

}  // namespace rhydb::query_engine::rhyql
