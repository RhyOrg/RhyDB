#include "rhydb/query_engine/catalog.h"

#include <memory>
#include <utility>

#include <fmt/format.h>

#include "rhydb/query_engine/view_definitions_table.h"

namespace rhydb::query_engine {

namespace {

std::map<std::string, ViewDefinition> readViews(const storage::Tables& tables) {
   std::map<std::string, ViewDefinition> result;
   const auto table = findViewDefinitionsTable(tables);
   if (table == nullptr) {
      return result;
   }
   for (auto& [name, query] : readViewDefinitions(*table)) {
      if (!result.contains(name)) {
         result.emplace(name, ViewDefinition{.name = name, .query = std::move(query)});
      }
   }
   return result;
}

}  // namespace

Catalog::Catalog(const storage::Tables& tables, std::map<std::string, ViewDefinition> views)
    : tables_(tables),
      views_(std::move(views)) {}

Catalog Catalog::fromTables(const storage::Tables& tables) {
   return Catalog{tables, readViews(tables)};
}

std::shared_ptr<storage::Table> Catalog::findTable(const std::string& name) const {
   const auto table = tables_.get().find(schema::TableName{name});
   if (table == tables_.get().end()) {
      return nullptr;
   }
   return table->second;
}

const ViewDefinition* Catalog::findView(const std::string& name) const {
   const auto view = views_.find(name);
   return view == views_.end() ? nullptr : &view->second;
}

std::expected<std::shared_ptr<storage::Table>, std::string> Catalog::findWritableTable(
   const std::string& name
) const {
   // Views first, as findTable may return the materialization of a view under its name (#1818)
   if (findView(name) != nullptr) {
      return std::unexpected{fmt::format("'{}' is a view, not a table", name)};
   }
   auto table = findTable(name);
   if (table == nullptr) {
      return std::unexpected{fmt::format("table '{}' not found in database", name)};
   }
   if (auto reason = whyNotWritable(tables_.get(), name)) {
      return std::unexpected{std::move(*reason)};
   }
   return table;
}

Catalog Catalog::withView(const std::string& name, std::string query) const {
   auto views = views_;
   views.insert_or_assign(name, ViewDefinition{.name = name, .query = std::move(query)});
   return Catalog{tables_.get(), std::move(views)};
}

const storage::Tables& Catalog::tables() const {
   return tables_.get();
}

}  // namespace rhydb::query_engine
