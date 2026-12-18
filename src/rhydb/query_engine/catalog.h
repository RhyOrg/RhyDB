#pragma once

#include <expected>
#include <functional>
#include <memory>
#include <string>

#include "rhydb/storage/table.h"

namespace rhydb::query_engine {

/// An immutable snapshot of the relations of a database, which names in place of a table are
/// resolved against. Currently, these are the tables of the database.
class Catalog {
  public:
   /// The tables of `tables`. `tables` must outlive the catalog.
   [[nodiscard]] static Catalog fromTables(const storage::Tables& tables);

   /// The table named `name`, or nullptr if there is none.
   [[nodiscard]] std::shared_ptr<storage::Table> find(const std::string& name) const;

   /// The table `name`, if a write statement may change its rows; otherwise why not.
   [[nodiscard]] std::expected<std::shared_ptr<storage::Table>, std::string> findWritableTable(
      const std::string& name
   ) const;

   /// The tables of the database, for code that executes queries during binding (e.g. to
   /// materialize a subquery) and for the planner.
   [[nodiscard]] const storage::Tables& tables() const;

  private:
   explicit Catalog(const storage::Tables& tables);

   std::reference_wrapper<const storage::Tables> tables_;
};

}  // namespace rhydb::query_engine
