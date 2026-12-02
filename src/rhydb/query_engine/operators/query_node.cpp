#include "rhydb/query_engine/operators/query_node.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <nlohmann/json.hpp>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/operators/bitmap_aggregation_node.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::operators {

std::string_view nodeKindToString(NodeKind kind) {
   switch (kind) {
      case NodeKind::AGGREGATE:
         return "Aggregate";
      case NodeKind::PROJECT:
         return "Project";
      case NodeKind::ORDER_BY:
         return "OrderBy";
      case NodeKind::ORDER_BY_WITH_LIMIT:
         return "OrderByWithLimit";
      case NodeKind::FETCH:
         return "Fetch";
      case NodeKind::FILTER:
         return "Filter";
      case NodeKind::UNRESOLVED_MUTATIONS_NUCLEOTIDE:
         return "UnresolvedMutationsNucleotide";
      case NodeKind::UNRESOLVED_MUTATIONS_AMINO_ACID:
         return "UnresolvedMutationsAminoAcid";
      case NodeKind::UNRESOLVED_INSERTIONS_NUCLEOTIDE:
         return "UnresolvedInsertionsNucleotide";
      case NodeKind::UNRESOLVED_INSERTIONS_AMINO_ACID:
         return "UnresolvedInsertionsAminoAcid";
      case NodeKind::UNRESOLVED_MOST_RECENT_COMMON_ANCESTOR:
         return "UnresolvedMostRecentCommonAncestor";
      case NodeKind::UNRESOLVED_PHYLO_SUBTREE:
         return "UnresolvedPhyloSubtree";
      case NodeKind::MUTATIONS_NUCLEOTIDE:
         return "MutationsNucleotide";
      case NodeKind::MUTATIONS_AMINO_ACID:
         return "MutationsAminoAcid";
      case NodeKind::INSERTIONS_NUCLEOTIDE:
         return "InsertionsNucleotide";
      case NodeKind::INSERTIONS_AMINO_ACID:
         return "InsertionsAminoAcid";
      case NodeKind::MOST_RECENT_COMMON_ANCESTOR:
         return "MostRecentCommonAncestor";
      case NodeKind::PHYLO_SUBTREE:
         return "PhyloSubtree";
      case NodeKind::TABLE_SCAN:
         return "TableScan";
      case NodeKind::COUNT_FILTER:
         return "CountFilter";
      case NodeKind::MAP:
         return "Map";
      case NodeKind::UNION_ALL:
         return "UnionAll";
      case NodeKind::JOIN:
         return "Join";
      case NodeKind::SCHEMA:
         return "Schema";
      case NodeKind::TABLES_LIST:
         return "TablesList";
      case NodeKind::TABLE_LITERAL:
         return "TableLiteral";
      case NodeKind::BITMAP_AGGREGATION:
         return "BitmapAggregation";
      case NodeKind::TRANSITIVE_CLOSURE:
         return "TransitiveClosure";
      case NodeKind::WITH_ORDINALITY:
         return "WithOrdinality";
   }
   RHYDB_UNREACHABLE();
}

nlohmann::json columnToJson(const schema::ColumnIdentifier& column) {
   return {
      {"name", column.name},
      {"type", schema::dataTypeToString(column.type)},
   };
}

nlohmann::json columnsToJson(const std::vector<schema::ColumnIdentifier>& columns) {
   nlohmann::json result = nlohmann::json::array();
   for (const auto& column : columns) {
      result.push_back(columnToJson(column));
   }
   return result;
}

namespace {

std::string columnToString(const schema::ColumnIdentifier& column) {
   return fmt::format("{}:{}", column.name, schema::dataTypeToString(column.type));
}

}  // namespace

void verifyColumnProvided(
   const QueryNode& node,
   const schema::ColumnIdentifier& column,
   const std::vector<schema::ColumnIdentifier>& available
) {
   if (std::ranges::find(available, column) != available.end()) {
      return;
   }
   std::vector<std::string> available_columns;
   available_columns.reserve(available.size());
   for (const auto& available_column : available) {
      available_columns.push_back(columnToString(available_column));
   }
   RHYDB_PANIC(
      "{} references column {}, which its input does not provide. The input provides [{}].",
      nodeKindToString(node.kind()),
      columnToString(column),
      fmt::join(available_columns, ", ")
   );
}

void verifyColumnsProvided(
   const QueryNode& node,
   const std::vector<schema::ColumnIdentifier>& columns,
   const std::vector<schema::ColumnIdentifier>& available
) {
   for (const auto& column : columns) {
      verifyColumnProvided(node, column, available);
   }
}

void verifyColumnsProvided(
   const QueryNode& node,
   const scalar_expressions::ScalarExpression& expression,
   const std::vector<schema::ColumnIdentifier>& available
) {
   for (const auto& column : expression.freeIUs()) {
      verifyColumnProvided(node, column, available);
   }
}

// Tolerates one known inconsistency, until plan columns are identified by more than their name:
// AggregationRewritePass replaces an AggregateNode by a BitmapAggregationNode, which outputs an
// indexed group key with its plain type (see `IndexedColumnDimension::outputColumn`) where the
// AggregateNode kept it dictionary-encoded. The nodes above still reference the dictionary-encoded
// column; that works only because Arrow lowering looks columns up by name.
std::vector<schema::ColumnIdentifier> referenceableColumns(const QueryNode& child) {
   auto columns = child.getOutputSchema();
   if (const auto* bitmap_aggregation = dynamic_cast<const BitmapAggregationNode*>(&child)) {
      for (const auto& dimension : bitmap_aggregation->dimensions()) {
         if (const auto* indexed = std::get_if<IndexedColumnDimension>(&dimension)) {
            columns.push_back({.name = indexed->output_name, .type = indexed->column.type});
         }
      }
   }
   return columns;
}

// Tolerates one known inconsistency, until plan columns are identified by more than their name: a
// query sees a sequence column through the decompression map above the table scan (see
// `wrapWithDecompressIfNeeded`), typed STRING. FilterPushdownPass treats that map as an identity
// and pushes filters referencing its STRING output into the scan, where they are compiled against
// the stored sequence column by name.
std::vector<schema::ColumnIdentifier> filterableColumns(const storage::Table& table) {
   auto columns = table.schema->getColumnIdentifiers();
   const auto stored_columns = columns;
   for (const auto& column : stored_columns) {
      if (schema::isSequenceColumn(column.type)) {
         columns.push_back({.name = column.name, .type = schema::DataType::STRING});
      }
   }
   return columns;
}

}  // namespace rhydb::query_engine::operators
