#pragma once

#include <expected>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "rhydb/storage/table.h"

namespace rhydb::query_engine {

/// A view: a named query, stored as RhyQL source in the built-in table
/// schema::VIEW_DEFINITIONS_TABLE_NAME, that every query can use like a table. Where a query names
/// a view in place of a table, the definition expander parses the view's query and replaces the
/// name with it (see rhyql::parseQuery), so that the binder and the optimizer see through it.
struct ViewDefinition {
   std::string name;
   /// The RhyQL source of the view's query, as stored, which need not parse, e.g. if the language
   /// changed since the view was created
   std::string query;
};

/// An immutable snapshot of the relations (tables and views) of a database, which names in place of
/// a table are resolved against.
class Catalog {
  public:
   /// The tables of `tables` and the views defined in its view definitions table (see
   /// findViewDefinitionsTable), whose queries are not parsed here. A database without that table,
   /// or with a table of that name without its string columns, has no views; rows with a null name
   /// or query are no views either. If several rows define a view of the same name, which
   /// createView prevents, the first of them defines it. `tables` must outlive the catalog.
   [[nodiscard]] static Catalog fromTables(const storage::Tables& tables);

   /// The table named `name`, or nullptr if there is none. Callers must not assume that a view of
   /// that name does not exist: the materialization of a view (#1818) may be returned under the
   /// view's name.
   [[nodiscard]] std::shared_ptr<storage::Table> findTable(const std::string& name) const;

   /// The view named `name`, or nullptr if there is none. A pointer, as the view is owned by the
   /// catalog, valid as long as the catalog.
   [[nodiscard]] const ViewDefinition* findView(const std::string& name) const;

   /// The table `name`, if a write statement may change its rows; otherwise why not. A write
   /// statement may not change a view, nor the view definitions table (see whyNotWritable in
   /// view_definitions_table.h).
   [[nodiscard]] std::expected<std::shared_ptr<storage::Table>, std::string> findWritableTable(
      const std::string& name
   ) const;

   /// This catalog with the view `name` with the query `query` in place of the view of the same
   /// name, if there is one.
   [[nodiscard]] Catalog withView(const std::string& name, std::string query) const;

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
