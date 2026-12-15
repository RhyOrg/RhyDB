#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "rhydb/common/aligned_sequence.h"
#include "rhydb/common/buffer.h"
#include "rhydb/roaring_util/roaring_container.h"
#include "rhydb/storage/sequence/horizontal_coverage_index.h"
#include "rhydb/storage/sequence/vertical_sequence_index.h"

namespace rhydb::storage::column {
class RowCompaction;
}  // namespace rhydb::storage::column

namespace rhydb::storage::sequence {

/// The `uint8_t` id a `VerticalSequenceIndex` stores `symbol` as: its value. Together with
/// `symbolOfId`, the only conversion between the symbols of `SymbolType` and the stored ids.
template <typename SymbolType>
[[nodiscard]] constexpr uint8_t symbolId(typename SymbolType::Symbol symbol) {
   return static_cast<uint8_t>(symbol);
}

/// The symbol of the stored id `symbol_id`, which must be `< SymbolType::COUNT`.
template <typename SymbolType>
[[nodiscard]] constexpr SymbolType::Symbol symbolOfId(uint8_t symbol_id) {
   return static_cast<SymbolType::Symbol>(symbol_id);
}

/// The local reference the rows of sequence chunks are stored against: a row stores only where its
/// text differs from this reference. It is immutable and shared (via `std::shared_ptr`) by all
/// chunks stored against it, e.g. by the chunks of a sequence column with equal local references.
///
/// It is stored as a base text, shared by all references derived from it with
/// `withSymbolsReplaced`, and the (few) positions where it differs from the base. The local
/// references of a column's chunks are derived from the column's reference, so each costs only its
/// differences.
template <typename SymbolType>
class SequenceReference {
  public:
   using Symbol = SymbolType::Symbol;

   /// A `(position, symbol)` pair
   using SymbolAt = std::pair<uint32_t, Symbol>;

  private:
   struct Base {
      std::string text;
      std::vector<Symbol> symbols;
      /// The number of positions with the missing symbol
      size_t num_missing = 0;
   };

   std::shared_ptr<const Base> base;
   /// The positions where this reference differs from the base, with their symbols, ascending
   std::vector<SymbolAt> differences;
   bool contains_missing_symbol = false;

  public:
   /// Throws `std::invalid_argument` if `text` holds a character that is not a symbol of
   /// `SymbolType`. The text is stored as its symbols are written (e.g. "acgu" as "ACGT").
   explicit SequenceReference(std::string text);

   [[nodiscard]] static std::shared_ptr<const SequenceReference> create(std::string text) {
      return std::make_shared<const SequenceReference>(std::move(text));
   }

   /// The reference as text, one character per position: `SymbolType::symbolToChar(symbolAt(...))`.
   [[nodiscard]] std::string text() const;

   /// Writes the reference as text to `out`, which must hold `length()` characters.
   void writeText(char* out) const;

   /// The reference symbol at every position.
   [[nodiscard]] std::vector<Symbol> symbols() const;

   [[nodiscard]] size_t length() const { return base->text.size(); }

   [[nodiscard]] Symbol symbolAt(uint32_t position) const {
      if (differences.empty()) {
         return base->symbols[position];
      }
      return symbolAtWithDifferences(position);
   }

   /// Whether some position of the reference has the missing symbol (`SymbolType::SYMBOL_MISSING`).
   [[nodiscard]] bool containsMissingSymbol() const { return contains_missing_symbol; }

   /// A copy of this reference with the symbol at each `(position, symbol)` replaced (ascending
   /// positions). It shares the base text with this reference.
   [[nodiscard]] std::shared_ptr<const SequenceReference> withSymbolsReplaced(
      std::span<const SymbolAt> replacements
   ) const;

   /// The `(position, symbol)` of every position where this reference differs from `other`, which
   /// must have the same length, ascending.
   [[nodiscard]] std::vector<SymbolAt> differencesFrom(const SequenceReference& other) const;

   /// Bytes this reference holds in addition to its (shared) base text.
   [[nodiscard]] size_t differencesSizeInBytes() const {
      return differences.capacity() * sizeof(SymbolAt);
   }

   /// Whether both references have the same symbol at every position.
   [[nodiscard]] bool operator==(const SequenceReference& other) const;

  private:
   [[nodiscard]] Symbol symbolAtWithDifferences(uint32_t position) const;

   /// Whether a reference differing from the base by `differences_from_base` has the missing
   /// symbol somewhere
   [[nodiscard]] bool hasMissingSymbolWith(std::span<const SymbolAt> differences_from_base) const;
};

/// A set of symbols of `SymbolType`.
template <typename SymbolType>
class SymbolSet {
   using Symbol = SymbolType::Symbol;
   static_assert(SymbolType::COUNT <= 32);

   uint32_t mask = 0;

  public:
   SymbolSet() = default;

   [[nodiscard]] static SymbolSet of(std::span<const Symbol> symbols) {
      SymbolSet result;
      for (const auto symbol : symbols) {
         result.add(symbol);
      }
      return result;
   }

   void add(Symbol symbol) { mask |= uint32_t{1} << symbolId<SymbolType>(symbol); }

   [[nodiscard]] bool contains(Symbol symbol) const {
      return ((mask >> symbolId<SymbolType>(symbol)) & 1U) != 0;
   }

   [[nodiscard]] bool empty() const { return mask == 0; }

   /// The symbols of `SymbolType` that are not in this set
   [[nodiscard]] SymbolSet complement() const {
      constexpr uint32_t ALL_SYMBOLS =
         SymbolType::COUNT == 32 ? ~uint32_t{0} : (uint32_t{1} << SymbolType::COUNT) - 1;
      SymbolSet result;
      result.mask = ALL_SYMBOLS & ~mask;
      return result;
   }
};

/// The rows of one 2^16-row chunk of a sequence column: an immutable, self-contained value.
///
/// It bundles
///  - the chunk's `VerticalSequenceIndex` (for every position, the rows whose symbol differs from
///    the reference, one container per symbol),
///  - its `HorizontalCoverageIndex` (every row's covered range and the missing positions within,
///    and which rows are null), and
///  - the `SequenceReference` the rows are stored against.
///
/// Rows are addressed by their index in the chunk (`uint16_t`). The text of a non-null row is the
/// reference, with each symbol stored in the vertical index for the row written over it, and the
/// missing symbol written over every position the row does not cover. A null row has an empty
/// covered range.
///
/// Each index is a pointer-free blob in an immutable `common::Buffer`, which the chunk holds by
/// `std::shared_ptr`; `mutations()` and `coverage()` view a blob in O(1) on demand. A chunk thus
/// consists of three `std::shared_ptr`s (the reference and the two buffers), and copying it only
/// copies reference counts: the stored chunks of a column can be shared with their readers without
/// copying their buffers. Nothing mutates a finished chunk; `SequenceChunkBuilder` creates new
/// ones, and the `with...` functions return changed copies that share the unchanged buffers.
///
/// The vertical index stores the symbols of `SymbolType` as their `symbolId`.
template <typename SymbolType>
class SequenceChunk {
   using Reference = SequenceReference<SymbolType>;

   std::shared_ptr<const Reference> reference_;
   std::shared_ptr<const common::Buffer> mutations_buffer;
   std::shared_ptr<const common::Buffer> coverage_buffer;

  public:
   /// A chunk of the index blobs `mutations` (a `VerticalSequenceIndex`) and `coverage` (a
   /// `HorizontalCoverageIndex`), which must be valid and fit together (see `validate`). Only
   /// checked in debug builds: blobs that come from outside are checked by `load`.
   SequenceChunk(
      std::shared_ptr<const Reference> reference,
      std::shared_ptr<const common::Buffer> mutations,
      std::shared_ptr<const common::Buffer> coverage
   );

   /// Checks the index blobs (`fromBuffer`) and that the parts fit together: every symbol stored
   /// is stored for rows of the chunk, lies within the reference, is a symbol of `SymbolType` and
   /// is not the reference symbol there, and no row is covered beyond the reference. Throws
   /// `std::runtime_error` otherwise. O(size of the blobs).
   void validate() const;

   [[nodiscard]] uint32_t numRows() const { return coverage().numRows(); }

   [[nodiscard]] const Reference& reference() const { return *reference_; }

   [[nodiscard]] const std::shared_ptr<const Reference>& sharedReference() const {
      return reference_;
   }

   /// The length of the text of every non-null row.
   [[nodiscard]] size_t sequenceLength() const { return reference_->length(); }

   /// A view of `*mutationsBuffer()`, created on demand in O(1). It is valid as long as the buffer
   /// lives, i.e. as long as this chunk or a copy of it.
   [[nodiscard]] VerticalSequenceIndex mutations() const {
      return VerticalSequenceIndex::viewTrusted(*mutations_buffer);
   }

   /// A view of `*coverageBuffer()`, created on demand in O(1), valid as long as the buffer lives.
   [[nodiscard]] HorizontalCoverageIndex coverage() const {
      return HorizontalCoverageIndex::viewTrusted(*coverage_buffer);
   }

   /// The blob of `mutations()`.
   [[nodiscard]] const std::shared_ptr<const common::Buffer>& mutationsBuffer() const {
      return mutations_buffer;
   }

   /// The blob of `coverage()`.
   [[nodiscard]] const std::shared_ptr<const common::Buffer>& coverageBuffer() const {
      return coverage_buffer;
   }

   /// The null rows, a view into `*coverageBuffer()`.
   [[nodiscard]] roaring_util::RoaringContainerView nullRows() const {
      return coverage().nullRows();
   }

   [[nodiscard]] bool isNull(uint16_t row) const { return coverage().isNull(row); }

   /// A copy stored against `reference` with the vertical index blob `mutations`; the coverage
   /// (and with it the null rows) is shared with this chunk.
   [[nodiscard]] SequenceChunk withMutations(
      std::shared_ptr<const Reference> reference,
      std::shared_ptr<const common::Buffer> mutations
   ) const;

   /// The same rows stored against `reference` instead, which must have the same length: wherever
   /// the two references differ, the rows carrying the old reference symbol come to store it, and
   /// the rows storing the new reference symbol no longer do. Shares the coverage with this chunk,
   /// and the vertical index too if nothing changes in it.
   [[nodiscard]] SequenceChunk rebasedOnto(std::shared_ptr<const Reference> reference) const;

   /// This chunk without the rows `compaction` deletes from chunk `chunk_id`, the remaining rows
   /// renumbered as `compaction` renumbers them. The chunk must keep some of its rows.
   [[nodiscard]] SequenceChunk compacted(
      const column::RowCompaction& compaction,
      uint16_t chunk_id
   ) const;

   /// Bytes of the vertical index's container payloads.
   [[nodiscard]] size_t mutationsSizeInBytes() const;

   /// Bytes of the missing positions in the coverage index.
   [[nodiscard]] size_t missingSizeInBytes() const;

   /// Writes the chunk without its reference (which chunks share, see `load`): the index blobs as
   /// raw bytes, so loading them does not rebuild anything.
   template <class Archive>
   void save(Archive& archive) const {
      archive << *mutations_buffer;
      archive << *coverage_buffer;
   }

   /// Reads a chunk that `save` wrote, stored against `reference`, and validates it. Throws
   /// `std::runtime_error` if the parts are not a valid chunk.
   template <class Archive>
   [[nodiscard]] static SequenceChunk load(
      Archive& archive,
      std::shared_ptr<const Reference> reference
   ) {
      common::Buffer mutations;
      common::Buffer coverage;
      archive >> mutations;
      archive >> coverage;
      SequenceChunk chunk{
         std::move(reference),
         std::make_shared<const common::Buffer>(std::move(mutations)),
         std::make_shared<const common::Buffer>(std::move(coverage)),
      };
      chunk.validate();
      return chunk;
   }
};

/// Builds a `SequenceChunk` row by row, in row order.
template <typename SymbolType>
class SequenceChunkBuilder {
   using Symbol = SymbolType::Symbol;

   std::shared_ptr<const SequenceReference<SymbolType>> reference;
   /// The reference as text, materialized by the first `addText`
   std::string reference_text;
   HorizontalCoverageIndexBuilder coverage;
   /// Per position, `symbolId(symbol) << 16 | row` of every stored symbol, in row order. Sized
   /// lazily.
   std::vector<std::vector<uint32_t>> mutations_by_position;

   /// Records the `(position, symbol)` `mutations` of the row `row`, as `addRow` takes them.
   void addMutations(uint32_t row, std::span<const std::pair<uint32_t, Symbol>> mutations);

  public:
   explicit SequenceChunkBuilder(std::shared_ptr<const SequenceReference<SymbolType>> reference);

   /// Adds a row covering `coverage` with the `(position, symbol)` `mutations`, sorted by position,
   /// whose symbols differ from the reference symbol there. Missing positions outside the covered
   /// range are ignored.
   void addRow(const Coverage& coverage, std::span<const std::pair<uint32_t, Symbol>> mutations);

   /// Like `addRow(const Coverage&, ...)`, with the missing positions as ranges, as
   /// `HorizontalCoverageIndexBuilder::addRow` takes them.
   void addRow(
      uint32_t start,
      uint32_t end,
      std::span<const MissingRange> missing_ranges,
      std::span<const std::pair<uint32_t, Symbol>> mutations
   );

   /// Adds the row whose text is `sequence` placed at `offset`, diffed against the reference: the
   /// positions before `offset` and after the sequence, and those holding the missing symbol, are
   /// not covered. Throws `std::invalid_argument` on an illegal character or a sequence that does
   /// not fit into the reference.
   void addText(std::string_view sequence, uint32_t offset = 0);

   void addNullRow();

   [[nodiscard]] uint32_t numRows() const { return coverage.numRows(); }

   /// The chunk, stored against the reference the builder was created with.
   [[nodiscard]] SequenceChunk<SymbolType> finish() &&;

   /// The chunk, stored against its own local reference: at every position, the symbol most of
   /// the chunk's covered rows carry there (see `mostCommonSymbols`), derived from the builder's
   /// reference with `withSymbolsReplaced`. If that reference equals one of `known_references`,
   /// the chunk shares it.
   [[nodiscard]] SequenceChunk<SymbolType> finishWithLocalReference(
      std::span<const std::shared_ptr<const SequenceReference<SymbolType>>> known_references
   ) &&;
};

/// The symbols to replace in `chunk`'s reference so that, at every position, the reference symbol
/// is the symbol most of the chunk's covered rows carry there (a stored missing symbol counts as
/// carried). On a tie, the current reference symbol is kept, and among other symbols the one with
/// the lowest `symbolId` wins. A position no row covers keeps its symbol. As `(position, symbol)`,
/// in ascending position order.
template <typename SymbolType>
[[nodiscard]] std::vector<typename SequenceReference<SymbolType>::SymbolAt> mostCommonSymbols(
   const SequenceChunk<SymbolType>& chunk
);

}  // namespace rhydb::storage::sequence
