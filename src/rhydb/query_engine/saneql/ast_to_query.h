#pragma once

#include <memory>
#include <string_view>
#include <vector>

#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/query_engine/saneql/function_registry.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::saneql {

/// Converts the query `ast` to a query tree. Names in place of a table are resolved against the
/// catalog of `context`; a view is expanded, i.e. its query is converted in its place.
operators::QueryNodePtr convertToQueryTree(const ast::Expression& ast, const QueryContext& context);

operators::QueryNodePtr parseAndConvertToQueryTree(
   std::string_view query_string,
   const QueryContext& context
);

operators::QueryNodePtr convertExpression(const ast::Expression& ast, const QueryContext& context);

/// Converts a saneql expression into a boolean filter predicate. `schema` lists the
/// columns available where the predicate appears (the input table or child node's
/// output), used to resolve referenced columns to their full {name, type}. `context` gives
/// predicates access to the other tables of the database, so that a predicate may contain
/// subqueries (e.g. `in(<subquery>)`).
std::unique_ptr<scalar_expressions::ScalarExpression> convertToFilter(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
);

/// Scans the rows of `table` matching `filter`, a predicate over the table's columns, with every
/// column as queries see it: sequence and compressed string columns are decompressed into strings.
operators::QueryNodePtr makeTableScan(
   const std::shared_ptr<storage::Table>& table,
   std::unique_ptr<scalar_expressions::ScalarExpression> filter
);

/// Converts a saneql expression into a value-producing scalar expression: a literal (int, float,
/// string, bool or date), a reference to a column of `schema`, or a scalar function call.
/// `error_context` prefixes diagnostics so callers can describe where the expression appears
/// (e.g. "update() value of column 'age'"). `context` gives the expression access to the other
/// tables of the database.
std::unique_ptr<scalar_expressions::ScalarExpression> convertToScalar(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
);

}  // namespace rhydb::query_engine::saneql
