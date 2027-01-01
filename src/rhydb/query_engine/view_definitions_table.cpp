#include "rhydb/query_engine/view_definitions_table.h"

#include <optional>
#include <sstream>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

#include <fmt/format.h>
#include <nlohmann/json.hpp>
#include <roaring/roaring.hh>

#include "rhydb/append/ndjson_line_reader.h"
#include "rhydb/append/table_inserter.h"
#include "rhydb/query_engine/rhyql/parse_exception.h"
#include "rhydb/query_engine/rhyql/parser.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/column/string_column.h"

namespace rhydb::query_engine {

using storage::column::StringColumn;

namespace {

const StringColumn& nameColumn(const storage::Table& table) {
   return table.getColumn<StringColumn>(std::string{schema::VIEW_DEFINITIONS_NAME_COLUMN});
}

const StringColumn& queryColumn(const storage::Table& table) {
   return table.getColumn<StringColumn>(std::string{schema::VIEW_DEFINITIONS_QUERY_COLUMN});
}

}  // namespace

std::shared_ptr<storage::Table> findViewDefinitionsTable(const storage::Tables& tables) {
   const auto table =
      tables.find(schema::TableName{std::string{schema::VIEW_DEFINITIONS_TABLE_NAME}});
   if (
      table == tables.end() ||
      !table->second->hasColumn<StringColumn>(std::string{schema::VIEW_DEFINITIONS_NAME_COLUMN}) ||
      !table->second->hasColumn<StringColumn>(std::string{schema::VIEW_DEFINITIONS_QUERY_COLUMN})
   ) {
      return nullptr;
   }
   return table->second;
}

std::optional<std::string> whyNotWritable(
   const storage::Tables& tables,
   std::string_view table_name
) {
   if (
      table_name != schema::VIEW_DEFINITIONS_TABLE_NAME ||
      findViewDefinitionsTable(tables) == nullptr
   ) {
      return std::nullopt;
   }
   return fmt::format(
      "the table '{}' can only be changed with createView() and dropView()", table_name
   );
}

std::vector<std::string> viewLoadWarnings(const storage::Tables& tables) {
   std::vector<std::string> warnings;
   const auto table = findViewDefinitionsTable(tables);
   if (table == nullptr) {
      if (tables.contains(schema::TableName{std::string{schema::VIEW_DEFINITIONS_TABLE_NAME}})) {
         warnings.push_back(
            fmt::format(
               "The table '{}' does not have the string columns '{}' and '{}' of the built-in view "
               "definitions table, so views are disabled",
               schema::VIEW_DEFINITIONS_TABLE_NAME,
               schema::VIEW_DEFINITIONS_NAME_COLUMN,
               schema::VIEW_DEFINITIONS_QUERY_COLUMN
            )
         );
      }
      return warnings;
   }
   for (const auto& [name, query] : readViewDefinitions(*table)) {
      try {
         std::ignore = rhyql::Parser(query).parse();
      } catch (const rhyql::ParseException& exception) {
         warnings.push_back(
            fmt::format(
               "The view '{}' does not parse, queries that use it will fail: {}",
               name,
               exception.what()
            )
         );
      }
   }
   return warnings;
}

std::vector<ViewDefinitionRow> readViewDefinitions(const storage::Table& table) {
   const auto& name_column = nameColumn(table);
   const auto& query_column = queryColumn(table);
   std::vector<ViewDefinitionRow> result;
   for (const auto row_id : table.row_layout) {
      if (name_column.isNull(row_id) || query_column.isNull(row_id)) {
         continue;
      }
      result.push_back({
         .name = name_column.getValueString(row_id),
         .query = query_column.getValueString(row_id),
      });
   }
   return result;
}

Bitmap findViewDefinitionRows(const storage::Table& table, const std::string& name) {
   const auto& name_column = nameColumn(table);
   roaring::Roaring row_ids;
   for (const auto row_id : table.row_layout) {
      if (!name_column.isNull(row_id) && name_column.getValueString(row_id) == name) {
         row_ids.add(row_id.toGlobal());
      }
   }
   return Bitmap{std::move(row_ids)};
}

void appendViewDefinition(
   const std::shared_ptr<storage::Table>& table,
   const std::string& name,
   const std::string& query
) {
   const nlohmann::json row{
      {schema::VIEW_DEFINITIONS_NAME_COLUMN, name},
      {schema::VIEW_DEFINITIONS_QUERY_COLUMN, query},
   };
   std::stringstream ndjson{row.dump() + "\n"};
   append::NdjsonLineReader reader{ndjson};
   std::ignore = append::appendDataToTable(table, reader);
}

}  // namespace rhydb::query_engine
