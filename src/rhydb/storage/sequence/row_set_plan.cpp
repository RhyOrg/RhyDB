#include "rhydb/storage/sequence/row_set_plan.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <ranges>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>

#include "evobench/evobench.hpp"
#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/storage/sequence/sequence_chunk_algorithms.h"

namespace rhydb::storage::sequence {

using roaring_util::CopyOnWriteContainer;
using roaring_util::RoaringContainer;
using roaring_util::RoaringContainerView;

template <typename SymbolType>
ChunkGroup<SymbolType>::ChunkGroup(
   std::vector<std::shared_ptr<const SequenceChunk<SymbolType>>> chunks
)
    : chunks(std::move(chunks)),
      contains_every_chunk(std::ranges::all_of(this->chunks, [](const auto& chunk) {
         return chunk != nullptr;
      })) {}

template <typename SymbolType>
std::string ChunkGroup<SymbolType>::toString() const {
   if (contains_every_chunk) {
      return "all chunks";
   }
   std::vector<size_t> chunk_ids;
   for (size_t chunk_id = 0; chunk_id < chunks.size(); ++chunk_id) {
      if (chunks[chunk_id] != nullptr) {
         chunk_ids.push_back(chunk_id);
      }
   }
   return fmt::format("chunks {{{}}}", fmt::join(chunk_ids, ", "));
}

template <typename SymbolType>
CopyOnWriteContainer RowSetLeaf<SymbolType>::evaluate(uint16_t chunk_id) const {
   EVOBENCH_SCOPE("RowSetLeaf", "evaluate");
   const auto* chunk = chunks->chunk(chunk_id);
   if (chunk == nullptr) {
      return {};
   }
   switch (kind) {
      case Kind::ALL_ROWS:
         return CopyOnWriteContainer{RoaringContainer::ofRange(0, chunk->numRows())};
      case Kind::NULL_ROWS:
         return CopyOnWriteContainer{chunk->nullRows()};
      case Kind::STORED_ROWS_WITH: {
         // Read the vertical index directly, so that a single stored symbol, the common case, is
         // handed out as a view without allocating
         const auto& mutations = chunk->mutations();
         const auto entries = mutations.entriesAtPosition(position);
         const auto in_set = [&](const auto& entry) {
            return symbols.contains(symbolOfId<SymbolType>(entry.symbol));
         };
         const auto count = std::ranges::count_if(entries, in_set);
         if (count == 0) {
            return {};
         }
         if (count == 1) {
            const auto& entry = *std::ranges::find_if(entries, in_set);
            return CopyOnWriteContainer{mutations.container(entry)};
         }
         std::vector<RoaringContainerView> stored_in_set;
         for (const auto& entry : entries | std::views::filter(in_set)) {
            stored_in_set.push_back(mutations.container(entry));
         }
         return CopyOnWriteContainer{roaring_util::fastUnion(stored_in_set)};
      }
      case Kind::COVERED_ROWS:
         return CopyOnWriteContainer{coveredRows(*chunk, position)};
   }
   RHYDB_UNREACHABLE();
}

template <typename SymbolType>
bool RowSetLeaf<SymbolType>::contains(uint16_t chunk_id, uint16_t row) const {
   const auto* chunk = chunks->chunk(chunk_id);
   if (chunk == nullptr) {
      return false;
   }
   switch (kind) {
      case Kind::ALL_ROWS:
         return true;
      case Kind::NULL_ROWS:
         return chunk->isNull(row);
      case Kind::STORED_ROWS_WITH: {
         const auto& mutations = chunk->mutations();
         return std::ranges::any_of(mutations.entriesAtPosition(position), [&](const auto& entry) {
            return symbols.contains(symbolOfId<SymbolType>(entry.symbol)) &&
                   mutations.container(entry).contains(row);
         });
      }
      case Kind::COVERED_ROWS:
         return chunk->coverage().covers(row, position);
   }
   RHYDB_UNREACHABLE();
}

template <typename SymbolType>
std::string RowSetLeaf<SymbolType>::toString() const {
   switch (kind) {
      case Kind::ALL_ROWS:
         return fmt::format("AllRows on {}", chunks->toString());
      case Kind::NULL_ROWS:
         return fmt::format("NullRows on {}", chunks->toString());
      case Kind::STORED_ROWS_WITH: {
         std::string symbol_chars;
         for (const auto symbol : SymbolType::SYMBOLS) {
            if (symbols.contains(symbol)) {
               symbol_chars.push_back(SymbolType::symbolToChar(symbol));
            }
         }
         return fmt::format(
            "StoredRowsWith({}, {{{}}}) on {}", position, symbol_chars, chunks->toString()
         );
      }
      case Kind::COVERED_ROWS:
         return fmt::format("CoveredRows({}) on {}", position, chunks->toString());
   }
   RHYDB_UNREACHABLE();
}

template <typename SymbolType>
RowSetPlan<SymbolType> RowSetPlan<SymbolType>::ofLeaf(RowSetLeaf<SymbolType> leaf) {
   return {.kind = Kind::LEAF, .leaf = std::move(leaf), .children = {}};
}

template <typename SymbolType>
RowSetPlan<SymbolType> RowSetPlan<SymbolType>::unionOf(std::vector<RowSetPlan> children) {
   return {.kind = Kind::UNION, .leaf = std::nullopt, .children = std::move(children)};
}

template <typename SymbolType>
RowSetPlan<SymbolType> RowSetPlan<SymbolType>::difference(RowSetPlan left, RowSetPlan right) {
   std::vector<RowSetPlan> children;
   children.push_back(std::move(left));
   children.push_back(std::move(right));
   return {.kind = Kind::DIFFERENCE, .leaf = std::nullopt, .children = std::move(children)};
}

template <typename SymbolType>
// NOLINTNEXTLINE(misc-no-recursion)
std::string RowSetPlan<SymbolType>::toString() const {
   switch (kind) {
      case Kind::LEAF:
         return leaf->toString();
      case Kind::UNION: {
         std::vector<std::string> child_strings;
         child_strings.reserve(children.size());
         for (const auto& child : children) {
            child_strings.push_back(child.toString());
         }
         return fmt::format("Union({})", fmt::join(child_strings, ", "));
      }
      case Kind::DIFFERENCE:
         return fmt::format(
            "Difference({}, {})", children.at(0).toString(), children.at(1).toString()
         );
   }
   RHYDB_UNREACHABLE();
}

namespace {

/// The plan of `planSymbolsAt` for the chunks of `group`, which agree on whether their reference
/// symbol at `position` is in `symbols`:
///
///   reference in set | missing in set | rows
///   -----------------+----------------+-------------------------------------------
///   no               | no             | StoredRowsWith(symbols)
///   no               | yes            | (AllRows - CoveredRows) | StoredRowsWith(symbols)
///   yes              | no             | CoveredRows - StoredRowsWith(!symbols)
///   yes              | yes            | AllRows - StoredRowsWith(!symbols)
///
/// A null row covers no position and stores no symbol, so the plans with `AllRows` contain the
/// null rows and the others do not; they are removed or added to select them exactly if
/// `with_null_rows`.
template <typename SymbolType>
RowSetPlan<SymbolType> planGroup(
   const std::shared_ptr<const ChunkGroup<SymbolType>>& group,
   bool group_has_null_rows,
   uint32_t position,
   SymbolSet<SymbolType> symbols,
   bool reference_in_set,
   bool with_null_rows
) {
   using Plan = RowSetPlan<SymbolType>;
   using Leaf = RowSetLeaf<SymbolType>;
   const auto leaf = [&](Leaf::Kind kind, SymbolSet<SymbolType> leaf_symbols = {}) {
      return Plan::ofLeaf(
         Leaf{.kind = kind, .chunks = group, .position = position, .symbols = leaf_symbols}
      );
   };
   const bool missing_in_set = symbols.contains(SymbolType::SYMBOL_MISSING);

   Plan plan = [&] {
      if (reference_in_set) {
         return Plan::difference(
            leaf(missing_in_set ? Leaf::Kind::ALL_ROWS : Leaf::Kind::COVERED_ROWS),
            leaf(Leaf::Kind::STORED_ROWS_WITH, symbols.complement())
         );
      }
      if (missing_in_set) {
         std::vector<Plan> children;
         children.push_back(
            Plan::difference(leaf(Leaf::Kind::ALL_ROWS), leaf(Leaf::Kind::COVERED_ROWS))
         );
         children.push_back(leaf(Leaf::Kind::STORED_ROWS_WITH, symbols));
         return Plan::unionOf(std::move(children));
      }
      return leaf(Leaf::Kind::STORED_ROWS_WITH, symbols);
   }();

   if (!group_has_null_rows || missing_in_set == with_null_rows) {
      return plan;
   }
   if (missing_in_set) {
      return Plan::difference(std::move(plan), leaf(Leaf::Kind::NULL_ROWS));
   }
   std::vector<Plan> children;
   children.push_back(std::move(plan));
   children.push_back(leaf(Leaf::Kind::NULL_ROWS));
   return Plan::unionOf(std::move(children));
}

}  // namespace

template <typename SymbolType>
RowSetPlan<SymbolType> planSymbolsAt(
   std::span<const std::shared_ptr<const SequenceChunk<SymbolType>>> chunks,
   uint32_t position,
   SymbolSet<SymbolType> symbols,
   bool with_null_rows
) {
   // Group 1 holds the chunks whose reference symbol at `position` is in `symbols`. The chunks are
   // copied into a group only once its members are known, mostly all chunks at once.
   std::vector<uint8_t> group_of_chunk(chunks.size());
   std::array<bool, 2> group_is_empty{true, true};
   std::array<bool, 2> group_has_null_rows{false, false};
   for (size_t chunk_id = 0; chunk_id < chunks.size(); ++chunk_id) {
      const auto& chunk = *chunks[chunk_id];
      const uint8_t group = symbols.contains(chunk.reference().symbolAt(position)) ? 1 : 0;
      group_of_chunk[chunk_id] = group;
      group_is_empty.at(group) = false;
      group_has_null_rows.at(group) = group_has_null_rows.at(group) || !chunk.nullRows().empty();
   }
   std::array<std::vector<std::shared_ptr<const SequenceChunk<SymbolType>>>, 2> groups;
   for (size_t group = 0; group < groups.size(); ++group) {
      if (group_is_empty.at(1 - group)) {
         groups.at(group).assign(chunks.begin(), chunks.end());
      } else if (!group_is_empty.at(group)) {
         groups.at(group).resize(chunks.size());
         for (size_t chunk_id = 0; chunk_id < chunks.size(); ++chunk_id) {
            if (group_of_chunk[chunk_id] == group) {
               groups.at(group)[chunk_id] = chunks[chunk_id];
            }
         }
      }
   }

   std::vector<RowSetPlan<SymbolType>> group_plans;
   for (size_t group = 0; group < groups.size(); ++group) {
      if (group_is_empty.at(group)) {
         continue;
      }
      group_plans.push_back(planGroup(
         std::make_shared<const ChunkGroup<SymbolType>>(std::move(groups.at(group))),
         group_has_null_rows.at(group),
         position,
         symbols,
         /*reference_in_set=*/group == 1,
         with_null_rows
      ));
   }
   if (group_plans.size() == 1) {
      return std::move(group_plans.front());
   }
   return RowSetPlan<SymbolType>::unionOf(std::move(group_plans));
}

template class ChunkGroup<Nucleotide>;
template class ChunkGroup<AminoAcid>;
template struct RowSetLeaf<Nucleotide>;
template struct RowSetLeaf<AminoAcid>;
template struct RowSetPlan<Nucleotide>;
template struct RowSetPlan<AminoAcid>;

template RowSetPlan<Nucleotide> planSymbolsAt(
   std::span<const std::shared_ptr<const SequenceChunk<Nucleotide>>> chunks,
   uint32_t position,
   SymbolSet<Nucleotide> symbols,
   bool with_null_rows
);
template RowSetPlan<AminoAcid> planSymbolsAt(
   std::span<const std::shared_ptr<const SequenceChunk<AminoAcid>>> chunks,
   uint32_t position,
   SymbolSet<AminoAcid> symbols,
   bool with_null_rows
);

}  // namespace rhydb::storage::sequence
