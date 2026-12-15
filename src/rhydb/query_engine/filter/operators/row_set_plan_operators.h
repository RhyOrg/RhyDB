#pragma once

#include <cstdint>
#include <memory>
#include <string>

#include "rhydb/common/bitmap.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/storage/column/row_layout.h"
#include "rhydb/storage/sequence/row_set_plan.h"

/// The translation of a sequence storage `RowSetPlan` into filter operators. The expensive leaves
/// stay lazy: they call back into storage chunk by chunk, so the chunks a query never evaluates are
/// never computed. A leaf owns the chunks it reads (`storage::sequence::ChunkGroup`).
namespace rhydb::query_engine::filter::operators {

/// The rows of a cheap leaf, whose rows storage hands out as views of its indexes. They are
/// collected for all chunks up front, which costs no more than evaluating them chunk by chunk and
/// keeps the evaluation of a chunk a lookup. The leaf is kept, as it owns the chunks the views
/// borrow.
template <typename SymbolType>
class RowSetLeafScan : public Operator {
   storage::sequence::RowSetLeaf<SymbolType> leaf;
   Bitmap rows;

  public:
   RowSetLeafScan(
      storage::sequence::RowSetLeaf<SymbolType> leaf,
      storage::column::RowLayout row_layout
   );

   ~RowSetLeafScan() noexcept override;

   [[nodiscard]] Type type() const override { return ROW_SET_LEAF_SCAN; }

   [[nodiscard]] roaring_util::CopyOnWriteContainer evaluateChunk(uint16_t chunk_id) const override;

   [[nodiscard]] std::string toString() const override;
};

/// Matches the rows of a leaf (or, if negated, the other rows), row by row or a chunk at a time.
/// For the leaves that storage computes by scanning, for which `Selection` matching only some rows
/// is cheaper than evaluating the whole chunk.
template <typename SymbolType>
class RowSetLeafPredicate : public Predicate {
   storage::sequence::RowSetLeaf<SymbolType> leaf;
   bool negated;

  public:
   explicit RowSetLeafPredicate(
      storage::sequence::RowSetLeaf<SymbolType> leaf,
      bool negated = false
   );

   ~RowSetLeafPredicate() noexcept override;

   [[nodiscard]] std::string toString() const override;
   [[nodiscard]] bool match(storage::column::RowId row_id) const override;
   [[nodiscard]] roaring_util::RoaringContainer makeChunk(
      uint16_t chunk_id,
      uint32_t chunk_size
   ) const override;
   [[nodiscard]] bool evaluatesChunksInBulk() const override { return true; }
   [[nodiscard]] double estimateSelectivity(uint32_t row_count) const override;

   [[nodiscard]] std::unique_ptr<Predicate> copy() const override;
   [[nodiscard]] std::unique_ptr<Predicate> negate() const override;
};

/// The filter operator selecting the rows of `plan`
template <typename SymbolType>
[[nodiscard]] std::unique_ptr<Operator> compileRowSetPlan(
   const storage::sequence::RowSetPlan<SymbolType>& plan,
   const storage::column::RowLayout& row_layout
);

}  // namespace rhydb::query_engine::filter::operators
