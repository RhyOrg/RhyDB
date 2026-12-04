#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "rhydb/roaring_util/roaring_container.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

/// The algorithms on the rows of a single `SequenceChunk`. Each takes the chunk and, where it
/// works on a selection, the selected rows as a roaring container of row-in-chunk indexes, which
/// must be rows of the chunk (`< chunk.numRows()`; asserted). They only need the chunk, not the
/// sequence column it belongs to.
///
/// The selected rows may include null rows. A null row covers no position: its text (as
/// `reconstructSequences` writes it) is all missing symbols. Callers that distinguish null rows
/// consult `SequenceChunk::nullRows()`.
namespace rhydb::storage::sequence {

/// Writes the texts of the selected `rows` one after the other into `texts`, which holds
/// `rows.getCardinality() * chunk.sequenceLength()` characters: the text of the `i`-th row of
/// `rows` (in ascending order) to the `chunk.sequenceLength()` characters at offset
/// `i * chunk.sequenceLength()`.
template <typename SymbolType>
void reconstructSequences(
   const SequenceChunk<SymbolType>& chunk,
   roaring_util::RoaringContainerView rows,
   std::span<char> texts
);

/// The texts of the selected `rows`, in ascending row order. Like
/// `reconstructSequences(chunk, rows, texts)`, which writes them into one contiguous buffer the
/// caller provides instead.
template <typename SymbolType>
[[nodiscard]] std::vector<std::string> reconstructSequences(
   const SequenceChunk<SymbolType>& chunk,
   roaring_util::RoaringContainerView rows
);

/// Writes the character at `position` (< `chunk.sequenceLength()`) of the text of each selected
/// row to `symbols[i]`, for the `i`-th row of `rows` (in ascending order): the character
/// `reconstructSequences` writes there, without reconstructing the texts.
template <typename SymbolType>
void symbolsAt(
   const SequenceChunk<SymbolType>& chunk,
   uint32_t position,
   roaring_util::RoaringContainerView rows,
   std::span<char> symbols
);

/// The symbols stored at `position` and the rows (of all rows of the chunk) storing each, in
/// ascending symbol order: the rows whose text has that symbol, which differs from the reference
/// symbol there. Views into the chunk's buffers, valid as long as the chunk's buffers live.
template <typename SymbolType>
[[nodiscard]] std::vector<
   std::pair<typename SymbolType::Symbol, roaring_util::RoaringContainerView>>
storedSymbolsAt(const SequenceChunk<SymbolType>& chunk, uint32_t position);

/// The selected non-null rows whose text has one of `symbols` at `position` (the missing symbol
/// included: a row that does not cover `position` has the missing symbol there).
template <typename SymbolType>
[[nodiscard]] roaring_util::RoaringContainer rowsWithSymbolsAt(
   const SequenceChunk<SymbolType>& chunk,
   uint32_t position,
   SymbolSet<SymbolType> symbols,
   roaring_util::RoaringContainerView rows
);

/// The rows of the chunk that cover `position`.
template <typename SymbolType>
[[nodiscard]] roaring_util::RoaringContainer coveredRows(
   const SequenceChunk<SymbolType>& chunk,
   uint32_t position
);

/// The selected rows that cover `position`.
template <typename SymbolType>
[[nodiscard]] roaring_util::RoaringContainer coveredRows(
   const SequenceChunk<SymbolType>& chunk,
   uint32_t position,
   roaring_util::RoaringContainerView rows
);

/// Per symbol of `SymbolType` and position, a number of rows.
template <typename SymbolType>
class SymbolCounts {
   using Symbol = SymbolType::Symbol;

   size_t length;
   std::vector<uint32_t> counts;

  public:
   explicit SymbolCounts(size_t length)
       : length(length),
         counts(SymbolType::COUNT * length, 0) {}

   [[nodiscard]] size_t sequenceLength() const { return length; }

   [[nodiscard]] uint32_t& at(Symbol symbol, uint32_t position) {
      return counts[(symbolId<SymbolType>(symbol) * length) + position];
   }

   [[nodiscard]] uint32_t at(Symbol symbol, uint32_t position) const {
      return counts[(symbolId<SymbolType>(symbol) * length) + position];
   }
};

/// Adds, for every position and symbol, the number of the chunk's rows that cover the position
/// and carry the symbol there (a symbol stored in the vertical index counts as such even if it is
/// the missing symbol). `counts` must be sized for the chunk's sequence length.
template <typename SymbolType>
void addSymbolCounts(const SequenceChunk<SymbolType>& chunk, SymbolCounts<SymbolType>& counts);

/// Like `addSymbolCounts(chunk, counts)`, counting only the selected `rows`.
template <typename SymbolType>
void addSymbolCounts(
   const SequenceChunk<SymbolType>& chunk,
   roaring_util::RoaringContainerView rows,
   SymbolCounts<SymbolType>& counts
);

/// The rows of a chunk grouped by the symbol their text has at a position, see
/// `groupRowsBySymbolAt`.
template <typename SymbolType>
struct SymbolGroups {
   /// Set if every row of the chunk has this symbol at the position (and none is null); `groups`
   /// is empty then.
   std::optional<typename SymbolType::Symbol> every_row_symbol;
   /// The groups of non-null rows by symbol, in ascending symbol order, none of them empty.
   /// Intersected with the selected rows, they partition the selected non-null rows; a group may
   /// hold rows that are not selected (e.g. a view of the stored rows of a symbol). Views borrow
   /// the chunk's buffers.
   std::vector<std::pair<typename SymbolType::Symbol, roaring_util::CopyOnWriteContainer>> groups;
   /// The chunk's null rows, if it has any (not intersected with the selected rows).
   std::optional<roaring_util::RoaringContainerView> null_rows;
};

/// Groups the selected `rows` by the symbol their text has at `position`, without materializing
/// what can be viewed: stored symbols are handed out as views into the chunk's buffers, and a
/// chunk whose rows all carry the same symbol is reported as such.
template <typename SymbolType>
[[nodiscard]] SymbolGroups<SymbolType> groupRowsBySymbolAt(
   const SequenceChunk<SymbolType>& chunk,
   uint32_t position,
   roaring_util::RoaringContainerView rows
);

}  // namespace rhydb::storage::sequence
