#include "rhydb/query_engine/filter/operators/row_set_plan_operators.h"

#include <memory>
#include <string>
#include <utility>

#include <fmt/format.h>

#include "evobench/evobench.hpp"
#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/complement.h"
#include "rhydb/query_engine/filter/operators/empty.h"
#include "rhydb/query_engine/filter/operators/intersection.h"
#include "rhydb/query_engine/filter/operators/union.h"

namespace rhydb::query_engine::filter::operators {

template <typename SymbolType>
RowSetLeafScan<SymbolType>::RowSetLeafScan(
   storage::sequence::RowSetLeaf<SymbolType> leaf,
   storage::column::RowLayout row_layout
)
    : Operator(std::move(row_layout)),
      leaf(std::move(leaf)),
      rows(Bitmap::fromChunks(this->row_layout.numChunks(), [this](size_t chunk_id) {
         return this->leaf.evaluate(static_cast<uint16_t>(chunk_id));
      })) {}

template <typename SymbolType>
RowSetLeafScan<SymbolType>::~RowSetLeafScan() noexcept = default;

template <typename SymbolType>
roaring_util::CopyOnWriteContainer RowSetLeafScan<SymbolType>::evaluateChunk(
   uint16_t chunk_id
) const {
   // A copy, so that a container owned by `rows` is cloned instead of borrowed
   return rows.containerAt(chunk_id);
}

template <typename SymbolType>
std::string RowSetLeafScan<SymbolType>::toString() const {
   return leaf.toString();
}

template <typename SymbolType>
RowSetLeafPredicate<SymbolType>::RowSetLeafPredicate(
   storage::sequence::RowSetLeaf<SymbolType> leaf,
   bool negated
)
    : leaf(std::move(leaf)),
      negated(negated) {}

template <typename SymbolType>
RowSetLeafPredicate<SymbolType>::~RowSetLeafPredicate() noexcept = default;

template <typename SymbolType>
std::string RowSetLeafPredicate<SymbolType>::toString() const {
   return fmt::format("{}{}", negated ? "!" : "", leaf.toString());
}

template <typename SymbolType>
bool RowSetLeafPredicate<SymbolType>::match(storage::column::RowId row_id) const {
   return leaf.contains(row_id.chunk_id, row_id.row_in_chunk) != negated;
}

template <typename SymbolType>
roaring_util::RoaringContainer RowSetLeafPredicate<SymbolType>::makeChunk(
   uint16_t chunk_id,
   uint32_t chunk_size
) const {
   EVOBENCH_SCOPE("RowSetLeafPredicate", "makeChunk");
   auto rows = leaf.evaluate(chunk_id);
   if (negated) {
      return roaring_util::complement(rows.view(), chunk_size);
   }
   return std::move(rows).intoOwning();
}

template <typename SymbolType>
double RowSetLeafPredicate<SymbolType>::estimateSelectivity(uint32_t /*row_count*/) const {
   return 0.1;
}

template <typename SymbolType>
std::unique_ptr<Predicate> RowSetLeafPredicate<SymbolType>::copy() const {
   return std::make_unique<RowSetLeafPredicate>(leaf, negated);
}

template <typename SymbolType>
std::unique_ptr<Predicate> RowSetLeafPredicate<SymbolType>::negate() const {
   return std::make_unique<RowSetLeafPredicate>(leaf, !negated);
}

template <typename SymbolType>
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<Operator> compileRowSetPlan(
   const storage::sequence::RowSetPlan<SymbolType>& plan,
   const storage::column::RowLayout& row_layout
) {
   using Plan = storage::sequence::RowSetPlan<SymbolType>;
   using Leaf = storage::sequence::RowSetLeaf<SymbolType>;
   switch (plan.kind) {
      case Plan::Kind::LEAF:
         if (plan.leaf->kind == Leaf::Kind::COVERED_ROWS) {
            return std::make_unique<Selection>(
               std::make_unique<RowSetLeafPredicate<SymbolType>>(*plan.leaf), row_layout
            );
         }
         return std::make_unique<RowSetLeafScan<SymbolType>>(*plan.leaf, row_layout);
      case Plan::Kind::UNION: {
         if (plan.children.empty()) {
            return std::make_unique<Empty>(row_layout);
         }
         if (plan.children.size() == 1) {
            return compileRowSetPlan(plan.children.front(), row_layout);
         }
         OperatorVector children;
         for (const auto& child : plan.children) {
            children.push_back(compileRowSetPlan(child, row_layout));
         }
         return std::make_unique<Union>(std::move(children), row_layout);
      }
      case Plan::Kind::DIFFERENCE: {
         const auto& left = plan.children.at(0);
         auto right = compileRowSetPlan(plan.children.at(1), row_layout);
         // All rows of the column minus the right side
         if (
            left.kind == Plan::Kind::LEAF && left.leaf->kind == Leaf::Kind::ALL_ROWS &&
            left.leaf->chunks->containsEveryChunk()
         ) {
            return std::make_unique<Complement>(std::move(right), row_layout);
         }
         OperatorVector non_negated;
         non_negated.push_back(compileRowSetPlan(left, row_layout));
         OperatorVector negated;
         negated.push_back(std::move(right));
         return std::make_unique<Intersection>(
            std::move(non_negated), std::move(negated), row_layout
         );
      }
   }
   RHYDB_UNREACHABLE();
}

template class RowSetLeafScan<Nucleotide>;
template class RowSetLeafScan<AminoAcid>;
template class RowSetLeafPredicate<Nucleotide>;
template class RowSetLeafPredicate<AminoAcid>;

template std::unique_ptr<Operator> compileRowSetPlan(
   const storage::sequence::RowSetPlan<Nucleotide>& plan,
   const storage::column::RowLayout& row_layout
);
template std::unique_ptr<Operator> compileRowSetPlan(
   const storage::sequence::RowSetPlan<AminoAcid>& plan,
   const storage::column::RowLayout& row_layout
);

}  // namespace rhydb::query_engine::filter::operators
