#include "rhydb/query_engine/filter/operators/is_in_covered_region.h"

#include <memory>
#include <string>

#include <fmt/format.h>

#include "evobench/evobench.hpp"
#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/storage/sequence/sequence_chunk_algorithms.h"

namespace rhydb::query_engine::filter::operators {

using storage::sequence::coveredRows;

template <typename SymbolType>
IsInCoveredRegion<SymbolType>::IsInCoveredRegion(
   Chunks chunks,
   uint32_t position_idx,
   Comparator comparator
)
    : chunks(chunks),
      position_idx(position_idx),
      comparator(comparator) {}

template <typename SymbolType>
IsInCoveredRegion<SymbolType>::~IsInCoveredRegion() noexcept = default;

template <typename SymbolType>
std::string IsInCoveredRegion<SymbolType>::toString() const {
   return fmt::format(
      "{}IsInCoveredRegion({})", comparator == Comparator::IS_COVERED ? "" : "!", position_idx
   );
}

template <typename SymbolType>
bool IsInCoveredRegion<SymbolType>::isCovered(storage::column::RowId row_id) const {
   return chunks[row_id.chunk_id]->coverage().covers(row_id.row_in_chunk, position_idx);
}

template <typename SymbolType>
bool IsInCoveredRegion<SymbolType>::match(storage::column::RowId row_id) const {
   return isCovered(row_id) == (comparator == Comparator::IS_COVERED);
}

template <typename SymbolType>
roaring_util::RoaringContainer IsInCoveredRegion<SymbolType>::makeChunk(
   uint16_t chunk_id,
   uint32_t chunk_size
) const {
   EVOBENCH_SCOPE("IsInCoveredRegion", "makeChunk");
   auto covered_rows = coveredRows(*chunks[chunk_id], position_idx);
   if (comparator == Comparator::IS_NOT_COVERED) {
      return roaring_util::complement(roaring_util::RoaringContainerView{covered_rows}, chunk_size);
   }
   return covered_rows;
}

template <typename SymbolType>
double IsInCoveredRegion<SymbolType>::estimateSelectivity(uint32_t /*row_count*/) const {
   EVOBENCH_SCOPE("IsInCoveredRegion", "estimateSelectivity");
   return 0.1;
}

template <typename SymbolType>
std::unique_ptr<Predicate> IsInCoveredRegion<SymbolType>::copy() const {
   return std::make_unique<IsInCoveredRegion>(chunks, position_idx, comparator);
}

template <typename SymbolType>
std::unique_ptr<Predicate> IsInCoveredRegion<SymbolType>::negate() const {
   const Comparator negated_comparator =
      comparator == Comparator::IS_COVERED ? Comparator::IS_NOT_COVERED : Comparator::IS_COVERED;
   return std::make_unique<IsInCoveredRegion>(chunks, position_idx, negated_comparator);
}

template class IsInCoveredRegion<Nucleotide>;
template class IsInCoveredRegion<AminoAcid>;

}  // namespace rhydb::query_engine::filter::operators
