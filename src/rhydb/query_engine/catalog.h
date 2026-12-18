#pragma once

#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine {

/// A view: a named query, stored as SaneQL source in the built-in table
/// schema::VIEW_DEFINITIONS_TABLE_NAME, that every query can use like a table. Where a query names
/// a view in place of a table, the binder expands the view's query and converts it in its place
/// (see saneql::convertToQueryTree), so that the optimizer sees through it.
struct ViewDefinition {
   std::string name;
   /// The SaneQL source of the view's query, as stored
   std::string query;
   /// The view as the parameterless definition `let name := query,`, whose body is `query` as
   /// parsed, with the calls of the standard library not yet expanded; or the error parsing
   /// `query`, e.g. because the language changed since the view was created.
   std::expected<std::shared_ptr<const saneql::ast::FunctionDefinition>, std::string> definition;

   /// Parses `query` into `definition`. Does not throw if it does not parse.
   [[nodiscard]] static ViewDefinition parse(std::string name, std::string query);
};

/// What a name in place of a table refers to.
using Relation = std::variant<std::shared_ptr<storage::Table>, ViewDefinition>;

/// An immutable snapshot of the relations (tables and views) of a database, which names in place of
/// a table are resolved against. The only reader of the rows of the view definitions table.
class Catalog {
  public:
   /// The tables of `tables` and the views defined in its view definitions table, each parsed
   /// once (see ViewDefinition::parse). A database without that table, or with a table of that
   /// name without its string columns, has no views; rows with a null name or query are no views
   /// either. If several rows define a view of the
   /// same name, which createView prevents, the first of them defines it. `tables` must outlive
   /// the catalog.
   [[nodiscard]] static Catalog fromTables(const storage::Tables& tables);

   /// The table or view named `name`. A table takes precedence over a view of the same name.
   [[nodiscard]] std::optional<Relation> find(const std::string& name) const;

   /// The table `name`, if a write statement may change its rows; otherwise why not. A write
   /// statement may not change a view, nor the view definitions table, which only createView and
   /// dropView change.
   [[nodiscard]] std::expected<std::shared_ptr<storage::Table>, std::string> findWritableTable(
      const std::string& name
   ) const;

   /// The views, ordered by name.
   [[nodiscard]] std::vector<ViewDefinition> views() const;

   /// This catalog with the view `name` with the query `query` (see ViewDefinition::parse) in
   /// place of the view of the same name, if there is one.
   [[nodiscard]] Catalog withView(std::string name, std::string query) const;

   /// The tables of the database, for code that executes queries during binding (e.g. to
   /// materialize a subquery) and for the planner.
   [[nodiscard]] const storage::Tables& tables() const;

  private:
   Catalog(const storage::Tables& tables, std::map<std::string, ViewDefinition> views);

   std::reference_wrapper<const storage::Tables> tables_;
   /// The views, by name
   std::map<std::string, ViewDefinition> views_;
};

}  // namespace rhydb::query_engine
