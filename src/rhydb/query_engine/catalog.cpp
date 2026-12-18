#include "rhydb/query_engine/catalog.h"

#include <fmt/format.h>

namespace rhydb::query_engine {

Catalog::Catalog(const storage::Tables& tables)
    : tables_(tables) {}

Catalog Catalog::fromTables(const storage::Tables& tables) {
   return Catalog{tables};
}

std::shared_ptr<storage::Table> Catalog::find(const std::string& name) const {
   const auto table = tables_.get().find(schema::TableName{name});
   if (table == tables_.get().end()) {
      return nullptr;
   }
   return table->second;
}

std::expected<std::shared_ptr<storage::Table>, std::string> Catalog::findWritableTable(
   const std::string& name
) const {
   auto table = find(name);
   if (table == nullptr) {
      return std::unexpected{fmt::format("table '{}' not found in database", name)};
   }
   return table;
}

const storage::Tables& Catalog::tables() const {
   return tables_.get();
}

}  // namespace rhydb::query_engine
