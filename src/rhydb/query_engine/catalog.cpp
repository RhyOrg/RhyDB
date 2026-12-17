#include "rhydb/query_engine/catalog.h"

#include <memory>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "rhydb/query_engine/saneql/parse_exception.h"
#include "rhydb/query_engine/saneql/parser.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/column/string_column.h"

namespace rhydb::query_engine {

using storage::column::StringColumn;

namespace {

std::map<std::string, ViewDefinition> readViews(const storage::Tables& tables) {
   std::map<std::string, ViewDefinition> result;
   const auto table =
      tables.find(schema::TableName{std::string{schema::VIEW_DEFINITIONS_TABLE_NAME}});
   if (table == tables.end()) {
      return result;
   }
   const std::string name_column_name{schema::VIEW_DEFINITIONS_NAME_COLUMN};
   const std::string query_column_name{schema::VIEW_DEFINITIONS_QUERY_COLUMN};
   if (
      !table->second->hasColumn<StringColumn>(name_column_name) ||
      !table->second->hasColumn<StringColumn>(query_column_name)
   ) {
      return result;
   }
   const auto& name_column = table->second->getColumn<StringColumn>(name_column_name);
   const auto& query_column = table->second->getColumn<StringColumn>(query_column_name);
   for (const auto row_id : table->second->row_layout) {
      if (name_column.isNull(row_id) || query_column.isNull(row_id)) {
         continue;
      }
      auto name = name_column.getValueString(row_id);
      if (result.contains(name)) {
         continue;
      }
      auto view = ViewDefinition::parse(name, query_column.getValueString(row_id));
      result.emplace(std::move(name), std::move(view));
   }
   return result;
}

}  // namespace

ViewDefinition ViewDefinition::parse(std::string name, std::string query) {
   ViewDefinition view{.name = std::move(name), .query = std::move(query), .definition = nullptr};
   try {
      view.definition =
         std::make_shared<const saneql::ast::FunctionDefinition>(saneql::ast::FunctionDefinition{
            .name = view.name,
            .parameters = {},
            .body = saneql::Parser(view.query).parse(),
            .location = {},
         });
   } catch (const saneql::ParseException& exception) {
      view.definition = std::unexpected{std::string{exception.what()}};
   }
   return view;
}

Catalog::Catalog(const storage::Tables& tables, std::map<std::string, ViewDefinition> views)
    : tables_(tables),
      views_(std::move(views)) {}

Catalog Catalog::fromTables(const storage::Tables& tables) {
   return Catalog{tables, readViews(tables)};
}

std::optional<Relation> Catalog::find(const std::string& name) const {
   const auto table = tables_.get().find(schema::TableName{name});
   if (table != tables_.get().end()) {
      return Relation{table->second};
   }
   const auto view = views_.find(name);
   if (view != views_.end()) {
      return Relation{view->second};
   }
   return std::nullopt;
}

std::expected<std::shared_ptr<storage::Table>, std::string> Catalog::findWritableTable(
   const std::string& name
) const {
   const auto relation = find(name);
   if (!relation.has_value()) {
      return std::unexpected{fmt::format("table '{}' not found in database", name)};
   }
   const auto* table = std::get_if<std::shared_ptr<storage::Table>>(&*relation);
   if (table == nullptr) {
      return std::unexpected{fmt::format("'{}' is a view, not a table", name)};
   }
   if (name == schema::VIEW_DEFINITIONS_TABLE_NAME) {
      return std::unexpected{
         fmt::format("the table '{}' can only be changed with createView() and dropView()", name)
      };
   }
   return *table;
}

std::vector<ViewDefinition> Catalog::views() const {
   std::vector<ViewDefinition> result;
   result.reserve(views_.size());
   for (const auto& [name, view] : views_) {
      result.push_back(view);
   }
   return result;
}

Catalog Catalog::withView(std::string name, std::string query) const {
   auto views = views_;
   auto view = ViewDefinition::parse(name, std::move(query));
   views.insert_or_assign(std::move(name), std::move(view));
   return Catalog{tables_.get(), std::move(views)};
}

const storage::Tables& Catalog::tables() const {
   return tables_.get();
}

}  // namespace rhydb::query_engine
