#pragma once

#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "rhydb/common/bitmap.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine {

// The layout of the built-in view definitions table (schema::VIEW_DEFINITIONS_TABLE_NAME): one row
// per view, with its name and its query as RhyQL source in the string columns
// schema::VIEW_DEFINITIONS_NAME_COLUMN and schema::VIEW_DEFINITIONS_QUERY_COLUMN. The Catalog reads
// the table, and createView and dropView change it, only through these functions.

/// A row of the view definitions table.
struct ViewDefinitionRow {
   std::string name;
   std::string query;
};

/// The view definitions table of `tables`, or nullptr if there is none with the string columns of
/// the built-in table, e.g. because a table of that name was created before views existed. Then
/// the database has no views.
[[nodiscard]] std::shared_ptr<storage::Table> findViewDefinitionsTable(
   const storage::Tables& tables
);

/// Why the rows of the table `table_name` of `tables` may not be changed by write statements or
/// appends, if it is the view definitions table (see findViewDefinitionsTable): only createView and
/// dropView change it. Nothing for any other table, including a table of that name without the
/// string columns of the built-in table, which is an ordinary table.
[[nodiscard]] std::optional<std::string> whyNotWritable(
   const storage::Tables& tables,
   std::string_view table_name
);

/// The problems with the views of `tables` to report when a database is loaded, which do not fail
/// the load: a table of the name of the view definitions table without its string columns, which
/// disables views (e.g. one created before views existed), and the views whose queries do not parse
/// (e.g. because the language changed since they were created), which fail only the queries that
/// use them.
[[nodiscard]] std::vector<std::string> viewLoadWarnings(const storage::Tables& tables);

/// The rows of `table`, a view definitions table, in row order, except those with a null name or
/// query.
[[nodiscard]] std::vector<ViewDefinitionRow> readViewDefinitions(const storage::Table& table);

/// The ids of the rows of `table`, a view definitions table, that define the view `name`.
[[nodiscard]] Bitmap findViewDefinitionRows(const storage::Table& table, const std::string& name);

/// Appends a row to `table`, a view definitions table, that defines the view `name` with the query
/// `query`. Row ids taken before stay valid.
void appendViewDefinition(
   const std::shared_ptr<storage::Table>& table,
   const std::string& name,
   const std::string& query
);

}  // namespace rhydb::query_engine
