#include "rhydb/query_engine/optimizer/node_resolution_pass.h"

#include <memory>
#include <optional>
#include <string_view>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/operators/insertions_node.h"
#include "rhydb/query_engine/operators/most_recent_common_ancestor_node.h"
#include "rhydb/query_engine/operators/mutations_node.h"
#include "rhydb/query_engine/operators/phylo_subtree_node.h"
#include "rhydb/query_engine/operators/schema_node.h"
#include "rhydb/query_engine/operators/table_scan_node.h"
#include "rhydb/query_engine/operators/unresolved_most_recent_common_ancestor_node.h"
#include "rhydb/query_engine/operators/unresolved_phylo_subtree_node.h"

namespace rhydb::query_engine::optimizer {

namespace {

/// The table scan an unresolved node reads, taken out of `node`, which may then only be destroyed
std::unique_ptr<operators::TableScanNode> releaseTableScan(
   operators::UnaryNode& node,
   std::string_view function
) {
   CHECK_RHYDB_QUERY(
      node.child().kind() == operators::NodeKind::TABLE_SCAN,
      "{}() must be applied to a table scan",
      function
   );
   return std::unique_ptr<operators::TableScanNode>(
      static_cast<operators::TableScanNode*>(node.releaseChild().release())
   );
}

}  // namespace

template <typename SymbolType>
// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedMutationsNode<SymbolType>& node
) {
   auto scan = releaseTableScan(node, "mutations");

   std::vector<schema::ColumnIdentifier> bound_sequence_columns;
   for (const auto& sequence_name : node.sequenceNames()) {
      auto column_identifier = scan->table()->schema->getColumn(sequence_name);
      CHECK_RHYDB_QUERY(
         column_identifier.has_value() &&
            column_identifier.value().type->getKind() == SymbolType::COLUMN_KIND,
         "The database does not contain the {} sequence '{}'",
         SymbolType::SYMBOL_NAME,
         sequence_name
      );
      bound_sequence_columns.emplace_back(column_identifier.value());
   }
   if (node.sequenceNames().empty()) {
      for (const auto& column_identifier :
           scan->table()->schema->template getColumnByType<typename SymbolType::Column>()) {
         bound_sequence_columns.emplace_back(column_identifier);
      }
   }

   std::vector<std::string_view> fields_to_use;
   if (node.fields().empty()) {
      fields_to_use = {
         operators::MutationsNode<SymbolType>::MUTATION_FROM_FIELD_NAME,
         operators::MutationsNode<SymbolType>::MUTATION_TO_FIELD_NAME,
         operators::MutationsNode<SymbolType>::POSITION_FIELD_NAME,
         operators::MutationsNode<SymbolType>::SEQUENCE_FIELD_NAME,
         operators::MutationsNode<SymbolType>::PROPORTION_FIELD_NAME,
         operators::MutationsNode<SymbolType>::COVERAGE_FIELD_NAME,
         operators::MutationsNode<SymbolType>::COUNT_FIELD_NAME,
      };
   } else {
      for (const auto& field_str : node.fields()) {
         auto it = std::ranges::find(operators::MutationsNode<SymbolType>::VALID_FIELDS, field_str);
         CHECK_RHYDB_QUERY(
            it != operators::MutationsNode<SymbolType>::VALID_FIELDS.end(),
            "The attribute 'fields' contains an invalid field '{}'. Valid fields are "
            "mutationFrom, mutationTo, position, sequenceName, proportion, coverage, count.",
            field_str
         );
         fields_to_use.push_back(*it);
      }
   }

   return std::make_unique<operators::MutationsNode<SymbolType>>(
      scan->table(),
      scan->releaseFilter(),
      std::move(bound_sequence_columns),
      node.minProportion(),
      std::move(fields_to_use)
   );
}

template <typename SymbolType>
// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedInsertionsNode<SymbolType>& node
) {
   auto scan = releaseTableScan(node, "insertions");

   std::vector<schema::ColumnIdentifier> bound_sequence_columns;
   for (const auto& sequence_name : node.sequenceNames()) {
      auto column_identifier = scan->table()->schema->getColumn(sequence_name);
      CHECK_RHYDB_QUERY(
         column_identifier.has_value() &&
            column_identifier.value().type->getKind() == SymbolType::COLUMN_KIND,
         "The database does not contain the {} sequence '{}'",
         SymbolType::SYMBOL_NAME,
         sequence_name
      );
      bound_sequence_columns.emplace_back(column_identifier.value());
   }
   if (node.sequenceNames().empty()) {
      for (const auto& column_identifier :
           scan->table()->schema->template getColumnByType<typename SymbolType::Column>()) {
         bound_sequence_columns.emplace_back(column_identifier);
      }
   }

   return std::make_unique<operators::InsertionsNode<SymbolType>>(
      scan->table(), scan->releaseFilter(), std::move(bound_sequence_columns)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedPhyloSubtreeNode& node
) {
   auto scan = releaseTableScan(node, "phyloSubtree");

   return std::make_unique<operators::PhyloSubtreeNode>(
      scan->table(),
      scan->releaseFilter(),
      node.columnName(),
      node.printNodesNotInTree(),
      node.contractUnaryNodes()
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedMostRecentCommonAncestorNode& node
) {
   auto scan = releaseTableScan(node, "mostRecentCommonAncestor");
   return std::make_unique<operators::MostRecentCommonAncestorNode>(
      scan->table(), scan->releaseFilter(), node.columnName(), node.printNodesNotInTree()
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr NodeResolutionPass::operator()(operators::SchemaNode& node) {
   // Resolution does not change a node's output schema, so the reported schema is unaffected.
   propagateToChild(node);
   return nullptr;
}

template operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedMutationsNode<rhydb::Nucleotide>&
);
template operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedMutationsNode<rhydb::AminoAcid>&
);
template operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedInsertionsNode<rhydb::Nucleotide>&
);
template operators::QueryNodePtr NodeResolutionPass::operator()(
   operators::UnresolvedInsertionsNode<rhydb::AminoAcid>&
);

}  // namespace rhydb::query_engine::optimizer
