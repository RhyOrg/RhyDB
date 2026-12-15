#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "rhydb/roaring_util/roaring_container.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

/// A row set plan describes a set of rows of a sequence column in terms of what the sequence
/// storage can evaluate per chunk, without evaluating it: leaves that storage computes lazily, one
/// chunk at a time, combined with plain set algebra. The query engine translates a plan into its
/// filter operators and executes it, without knowing how the leaves are stored.
namespace rhydb::storage::sequence {

/// The chunks of a sequence column that a `RowSetLeaf` is evaluated on, indexed by chunk id. It
/// holds the chunks it contains by `std::shared_ptr`, so a plan stays valid when the column appends
/// or replaces chunks.
template <typename SymbolType>
class ChunkGroup {
   /// Indexed by chunk id, nullptr for a chunk that is not in the group
   std::vector<std::shared_ptr<const SequenceChunk<SymbolType>>> chunks;
   bool contains_every_chunk;

  public:
   explicit ChunkGroup(std::vector<std::shared_ptr<const SequenceChunk<SymbolType>>> chunks);

   /// The chunk `chunk_id` if it is in the group, otherwise nullptr
   [[nodiscard]] const SequenceChunk<SymbolType>* chunk(uint16_t chunk_id) const {
      return chunk_id < chunks.size() ? chunks[chunk_id].get() : nullptr;
   }

   /// Whether every chunk of the column is in the group
   [[nodiscard]] bool containsEveryChunk() const { return contains_every_chunk; }

   [[nodiscard]] std::string toString() const;
};

/// A set of rows of the chunks of a `ChunkGroup` that the sequence storage computes per chunk. A
/// chunk that is not in the group has none of the rows.
template <typename SymbolType>
struct RowSetLeaf {
   enum class Kind : uint8_t {
      /// Every row
      ALL_ROWS,
      /// The rows without a sequence
      NULL_ROWS,
      /// The rows that store one of `symbols` at `position`: a symbol that differs from the chunk's
      /// reference symbol there. Cheap and usually sparse, read from the vertical index.
      STORED_ROWS_WITH,
      /// The rows that cover `position`. A scan of the coverage index, usually dense.
      COVERED_ROWS,
   };

   Kind kind;
   std::shared_ptr<const ChunkGroup<SymbolType>> chunks;
   uint32_t position = 0;
   SymbolSet<SymbolType> symbols;

   /// The rows of chunk `chunk_id` in the set. May borrow the chunk's buffers.
   [[nodiscard]] roaring_util::CopyOnWriteContainer evaluate(uint16_t chunk_id) const;

   /// Whether row `row` of chunk `chunk_id` is in the set, without evaluating the whole chunk
   [[nodiscard]] bool contains(uint16_t chunk_id, uint16_t row) const;

   [[nodiscard]] std::string toString() const;
};

/// A set of rows: a leaf, the union of the children (no rows without children), or the difference
/// of two children (the rows of the first that are not in the second).
template <typename SymbolType>
struct RowSetPlan {
   enum class Kind : uint8_t { LEAF, UNION, DIFFERENCE };

   Kind kind;
   std::optional<RowSetLeaf<SymbolType>> leaf;
   std::vector<RowSetPlan> children;

   [[nodiscard]] static RowSetPlan ofLeaf(RowSetLeaf<SymbolType> leaf);
   [[nodiscard]] static RowSetPlan unionOf(std::vector<RowSetPlan> children);
   [[nodiscard]] static RowSetPlan difference(RowSetPlan left, RowSetPlan right);

   [[nodiscard]] std::string toString() const;
};

/// The rows of `chunks` (indexed by chunk id) whose symbol at `position` is one of `symbols` (a row
/// that does not cover `position` has the missing symbol there), and the null rows exactly if
/// `with_null_rows`. Built from the chunks' metadata only: every chunk is planned against its own
/// local reference, and the chunks are grouped by whether their reference symbol at `position` is
/// in `symbols`, so the plan is the union of at most two group plans.
template <typename SymbolType>
[[nodiscard]] RowSetPlan<SymbolType> planSymbolsAt(
   std::span<const std::shared_ptr<const SequenceChunk<SymbolType>>> chunks,
   uint32_t position,
   SymbolSet<SymbolType> symbols,
   bool with_null_rows
);

}  // namespace rhydb::storage::sequence
