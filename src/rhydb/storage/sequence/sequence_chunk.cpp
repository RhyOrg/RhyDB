#include "rhydb/storage/sequence/sequence_chunk.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <fmt/format.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/aligned_sequence.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/storage/column/row_compaction.h"
#include "rhydb/storage/sequence/sequence_chunk_algorithms.h"

namespace rhydb::storage::sequence {

namespace {

template <typename SymbolType>
std::vector<typename SymbolType::Symbol> symbolsOf(std::string_view text) {
   std::vector<typename SymbolType::Symbol> symbols;
   symbols.reserve(text.size());
   for (const char character : text) {
      const auto symbol = SymbolType::charToSymbol(character);
      if (!symbol.has_value()) {
         throw std::invalid_argument(
            fmt::format(
               "illegal {} character '{}' in a reference",
               SymbolType::SYMBOL_NAME_LOWER_CASE,
               character
            )
         );
      }
      symbols.push_back(*symbol);
   }
   return symbols;
}

/// Diffs `sequence` against `reference`, whose text is `reference_text`
template <typename SymbolType>
CoverageAndMutations<SymbolType> diffAgainst(
   std::string_view sequence,
   uint32_t offset,
   const SequenceReference<SymbolType>& reference,
   std::string_view reference_text
) {
   // Compared without adding, which could overflow with a 32-bit `size_t` (wasm32).
   if (offset > reference.length() || sequence.size() > reference.length() - offset) {
      throw std::invalid_argument(
         fmt::format(
            "a sequence of length {} at offset {} does not fit into a reference of length {}",
            sequence.size(),
            offset,
            reference.length()
         )
      );
   }
   auto result = extractCoverageAndMutationsFromSequence<SymbolType>(
      sequence, offset, reference_text, reference.containsMissingSymbol()
   );
   if (!result.has_value()) {
      throw std::invalid_argument(result.error());
   }
   return std::move(result).value();
}

void assertNotNull(const std::shared_ptr<const common::Buffer>& buffer) {
   RHYDB_ASSERT(buffer != nullptr);
}

std::shared_ptr<const common::Buffer> share(common::Buffer buffer) {
   return std::make_shared<const common::Buffer>(std::move(buffer));
}

}  // namespace

template <typename SymbolType>
SequenceReference<SymbolType>::SequenceReference(std::string text) {
   auto new_base = std::make_shared<Base>();
   new_base->text = std::move(text);
   new_base->symbols = symbolsOf<SymbolType>(new_base->text);
   // Spell every symbol as it is written back (e.g. 'a' and 'U' as 'A' and 'T'), so that texts
   // reconstructed from the reference agree with its symbols
   for (size_t position = 0; position < new_base->symbols.size(); ++position) {
      new_base->text[position] = SymbolType::symbolToChar(new_base->symbols[position]);
   }
   new_base->num_missing =
      static_cast<size_t>(std::ranges::count(new_base->symbols, SymbolType::SYMBOL_MISSING));
   contains_missing_symbol = new_base->num_missing > 0;
   base = std::move(new_base);
}

template <typename SymbolType>
std::string SequenceReference<SymbolType>::text() const {
   std::string result(length(), ' ');
   writeText(result.data());
   return result;
}

template <typename SymbolType>
void SequenceReference<SymbolType>::writeText(char* out) const {
   std::copy_n(base->text.data(), base->text.size(), out);
   for (const auto& [position, symbol] : differences) {
      out[position] = SymbolType::symbolToChar(symbol);
   }
}

template <typename SymbolType>
std::vector<typename SymbolType::Symbol> SequenceReference<SymbolType>::symbols() const {
   std::vector<Symbol> result = base->symbols;
   for (const auto& [position, symbol] : differences) {
      result[position] = symbol;
   }
   return result;
}

template <typename SymbolType>
SymbolType::Symbol SequenceReference<SymbolType>::symbolAtWithDifferences(uint32_t position) const {
   const auto found = std::ranges::lower_bound(differences, position, {}, &SymbolAt::first);
   if (found != differences.end() && found->first == position) {
      return found->second;
   }
   return base->symbols[position];
}

template <typename SymbolType>
std::shared_ptr<const SequenceReference<SymbolType>> SequenceReference<
   SymbolType>::withSymbolsReplaced(std::span<const SymbolAt> replacements) const {
   // Merges the replacements (ascending) into the differences (ascending), dropping the positions
   // that come to carry the base symbol again
   std::vector<SymbolAt> merged;
   merged.reserve(differences.size() + replacements.size());
   auto difference = differences.begin();
   for (const auto& [position, symbol] : replacements) {
      RHYDB_ASSERT_LT(position, length());
      for (; difference != differences.end() && difference->first < position; ++difference) {
         merged.push_back(*difference);
      }
      if (difference != differences.end() && difference->first == position) {
         ++difference;
      }
      RHYDB_ASSERT(merged.empty() || merged.back().first < position);
      if (symbol != base->symbols[position]) {
         merged.emplace_back(position, symbol);
      }
   }
   merged.insert(merged.end(), difference, differences.end());
   auto result = std::make_shared<SequenceReference>(*this);
   result->contains_missing_symbol = hasMissingSymbolWith(merged);
   result->differences = std::move(merged);
   return result;
}

template <typename SymbolType>
bool SequenceReference<SymbolType>::hasMissingSymbolWith(
   std::span<const SymbolAt> differences_from_base
) const {
   size_t num_missing = base->num_missing;
   for (const auto& [position, symbol] : differences_from_base) {
      num_missing -= base->symbols[position] == SymbolType::SYMBOL_MISSING ? 1 : 0;
      num_missing += symbol == SymbolType::SYMBOL_MISSING ? 1 : 0;
   }
   return num_missing > 0;
}

template <typename SymbolType>
std::vector<typename SequenceReference<SymbolType>::SymbolAt> SequenceReference<
   SymbolType>::differencesFrom(const SequenceReference& other) const {
   RHYDB_ASSERT_EQ(length(), other.length());
   std::vector<SymbolAt> result;
   if (base == other.base) {
      // Only the positions where either differs from the shared base can differ
      std::vector<uint32_t> positions;
      positions.reserve(differences.size() + other.differences.size());
      for (const auto& [position, symbol] : differences) {
         positions.push_back(position);
      }
      for (const auto& [position, symbol] : other.differences) {
         positions.push_back(position);
      }
      std::ranges::sort(positions);
      const auto [first, last] = std::ranges::unique(positions);
      positions.erase(first, last);
      for (const uint32_t position : positions) {
         if (symbolAt(position) != other.symbolAt(position)) {
            result.emplace_back(position, symbolAt(position));
         }
      }
      return result;
   }
   const auto own_symbols = symbols();
   const auto other_symbols = other.symbols();
   for (uint32_t position = 0; position < own_symbols.size(); ++position) {
      if (own_symbols[position] != other_symbols[position]) {
         result.emplace_back(position, own_symbols[position]);
      }
   }
   return result;
}

template <typename SymbolType>
bool SequenceReference<SymbolType>::operator==(const SequenceReference& other) const {
   return length() == other.length() && differencesFrom(other).empty();
}

template <typename SymbolType>
SequenceChunk<SymbolType>::SequenceChunk(
   std::shared_ptr<const Reference> reference,
   std::shared_ptr<const common::Buffer> mutations,
   std::shared_ptr<const common::Buffer> coverage
)
    : reference_(std::move(reference)),
      mutations_buffer(std::move(mutations)),
      coverage_buffer(std::move(coverage)) {
   RHYDB_ASSERT(reference_ != nullptr);
   assertNotNull(mutations_buffer);
   assertNotNull(coverage_buffer);
   if constexpr (RHYDB_DEBUG_ASSERTIONS) {
      validate();
   }
}

template <typename SymbolType>
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void SequenceChunk<SymbolType>::validate() const {
   auto fail = [](std::string_view reason) {
      throw std::runtime_error(fmt::format("invalid sequence chunk: {}", reason));
   };
   const auto mutations = VerticalSequenceIndex::fromBuffer(*mutations_buffer);
   const auto entries = mutations.entries();
   const auto coverage = HorizontalCoverageIndex::fromBuffer(*coverage_buffer);
   if (!entries.empty() && entries.back().position >= reference_->length()) {
      fail(
         fmt::format(
            "a symbol is stored at position {} of a reference of length {}",
            entries.back().position,
            reference_->length()
         )
      );
   }
   for (const auto& entry : entries) {
      if (entry.symbol >= SymbolType::COUNT) {
         fail(
            fmt::format(
               "the symbol id {} is not a {} symbol",
               entry.symbol,
               SymbolType::SYMBOL_NAME_LOWER_CASE
            )
         );
      }
      // A row storing nothing at a position carries the reference symbol there, which is thus
      // never stored (the algorithms rely on it). Not even where the reference symbol is the
      // missing symbol: the builder records a missing symbol as a position the row does not cover,
      // and `rebasedOnto` drops the stored new reference symbol.
      if (symbolOfId<SymbolType>(entry.symbol) == reference_->symbolAt(entry.position)) {
         fail(
            fmt::format(
               "the reference symbol {} is stored at position {}", entry.symbol, entry.position
            )
         );
      }
      // Containers are not empty, so the largest row is one of the chunk's iff all of them are
      const uint16_t max_row = mutations.container(entry).maximum();
      if (max_row >= coverage.numRows()) {
         fail(
            fmt::format(
               "the row {} storing a symbol at position {} is not a row of the {} rows",
               max_row,
               entry.position,
               coverage.numRows()
            )
         );
      }
      for (const uint16_t row : mutations.container(entry)) {
         if (!coverage.covers(row, entry.position)) {
            fail(
               fmt::format("row {} stores a symbol at uncovered position {}", row, entry.position)
            );
         }
      }
   }
   // A row stores at most one symbol per position. The entries are sorted by position, so the
   // other containers at a position directly follow it.
   for (size_t i = 0; i < entries.size(); ++i) {
      for (size_t j = i + 1; j < entries.size() && entries[j].position == entries[i].position;
           ++j) {
         if (
            roaring_util::andCardinality(
               mutations.container(entries[i]), mutations.container(entries[j])
            ) != 0
         ) {
            fail(fmt::format("a row stores two symbols at position {}", entries[i].position));
         }
      }
   }
   if (coverage.numRows() > 0 && coverage.maxEnd() > reference_->length()) {
      fail(
         fmt::format(
            "a row is covered up to {}, beyond the reference of length {}",
            coverage.maxEnd(),
            reference_->length()
         )
      );
   }
}

template <typename SymbolType>
SequenceChunk<SymbolType> SequenceChunk<SymbolType>::withMutations(
   std::shared_ptr<const Reference> reference,
   std::shared_ptr<const common::Buffer> mutations
) const {
   return SequenceChunk{std::move(reference), std::move(mutations), coverage_buffer};
}

template <typename SymbolType>
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
SequenceChunk<SymbolType> SequenceChunk<SymbolType>::rebasedOnto(
   std::shared_ptr<const Reference> reference
) const {
   RHYDB_ASSERT(reference != nullptr);
   if (reference == reference_) {
      return *this;
   }
   RHYDB_ASSERT_EQ(reference->length(), reference_->length());

   const auto mutations = this->mutations();
   const auto coverage = this->coverage();
   std::vector<VerticalSequenceIndex::PositionReplacement> replacements;
   // Owns the containers the replacements view
   std::deque<roaring_util::RoaringContainer> old_reference_rows;
   for (const auto& [position, new_reference_symbol] : reference->differencesFrom(*reference_)) {
      const uint8_t old_symbol = symbolId<SymbolType>(reference_->symbolAt(position));
      const uint8_t new_symbol = symbolId<SymbolType>(new_reference_symbol);
      const auto entries = mutations.entriesAtPosition(position);
      std::vector<roaring_util::RoaringContainerView> stored;
      bool stores_new_symbol = false;
      for (const auto& entry : entries) {
         stored.push_back(mutations.container(entry));
         stores_new_symbol = stores_new_symbol || entry.symbol == new_symbol;
      }
      // The rows carrying the old reference symbol: covered, and storing no other symbol
      roaring_util::RoaringContainer carrying_old_symbol = coverage.coveredRows(position);
      if (!stored.empty() && !carrying_old_symbol.empty()) {
         const auto any_stored = roaring_util::fastUnion(stored);
         carrying_old_symbol -= roaring_util::RoaringContainerView{any_stored};
      }
      if (!stores_new_symbol && carrying_old_symbol.empty()) {
         continue;
      }

      VerticalSequenceIndex::PositionReplacement replacement{
         .position = position,
         .containers = {},
      };
      for (const auto& entry : entries) {
         if (entry.symbol != new_symbol) {
            replacement.containers.emplace_back(entry.symbol, mutations.container(entry));
         }
      }
      if (!carrying_old_symbol.empty()) {
         carrying_old_symbol.runOptimizeAndShrink();
         old_reference_rows.push_back(std::move(carrying_old_symbol));
         replacement.containers.emplace_back(
            old_symbol, roaring_util::RoaringContainerView{old_reference_rows.back()}
         );
      }
      std::ranges::sort(replacement.containers, {}, [](const auto& symbol_and_rows) {
         return symbol_and_rows.first;
      });
      replacements.push_back(std::move(replacement));
   }
   if (replacements.empty()) {
      return withMutations(std::move(reference), mutations_buffer);
   }
   return withMutations(std::move(reference), share(mutations.withPositionsReplaced(replacements)));
}

template <typename SymbolType>
SequenceChunk<SymbolType> SequenceChunk<SymbolType>::compacted(
   const column::RowCompaction& compaction,
   uint16_t chunk_id
) const {
   RHYDB_ASSERT(compaction.newChunkId(chunk_id).has_value());
   if (!compaction.losesSomeRows(chunk_id)) {
      return *this;
   }

   const auto mutations = this->mutations();
   const auto coverage = this->coverage();
   VerticalSequenceIndexBuilder mutations_builder;
   for (const auto& entry : mutations.entries()) {
      const auto rows = compaction.compacted(chunk_id, mutations.container(entry));
      mutations_builder.add(entry.position, entry.symbol, roaring_util::RoaringContainerView{rows});
   }

   // The remaining rows keep their order, so they are added in their new order
   HorizontalCoverageIndexBuilder coverage_builder;
   for (uint32_t row = 0; row < coverage.numRows(); ++row) {
      const column::RowId row_id{.chunk_id = chunk_id, .row_in_chunk = static_cast<uint16_t>(row)};
      if (!compaction.map(row_id).has_value()) {
         continue;
      }
      if (coverage.isNull(static_cast<uint16_t>(row))) {
         coverage_builder.addNullRow();
         continue;
      }
      const auto [start, end] = coverage.coverageRange(static_cast<uint16_t>(row));
      coverage_builder.addRow(start, end, coverage.missingRanges(static_cast<uint16_t>(row)));
   }

   return SequenceChunk{
      reference_,
      share(std::move(mutations_builder).finish()),
      share(std::move(coverage_builder).finish()),
   };
}

template <typename SymbolType>
size_t SequenceChunk<SymbolType>::mutationsSizeInBytes() const {
   return mutations().containersSizeInBytes();
}

template <typename SymbolType>
size_t SequenceChunk<SymbolType>::missingSizeInBytes() const {
   return coverage().missingSizeInBytes();
}

template <typename SymbolType>
SequenceChunkBuilder<SymbolType>::SequenceChunkBuilder(
   std::shared_ptr<const SequenceReference<SymbolType>> reference
)
    : reference(std::move(reference)) {
   RHYDB_ASSERT(this->reference != nullptr);
}

template <typename SymbolType>
void SequenceChunkBuilder<SymbolType>::addRow(
   const Coverage& coverage,
   std::span<const std::pair<uint32_t, Symbol>> mutations
) {
   const uint32_t row = numRows();
   this->coverage.addRow(coverage);
   addMutations(row, mutations);
}

template <typename SymbolType>
void SequenceChunkBuilder<SymbolType>::addRow(
   uint32_t start,
   uint32_t end,
   std::span<const MissingRange> missing_ranges,
   std::span<const std::pair<uint32_t, Symbol>> mutations
) {
   const uint32_t row = numRows();
   coverage.addRow(start, end, missing_ranges);
   addMutations(row, mutations);
}

template <typename SymbolType>
void SequenceChunkBuilder<SymbolType>::addMutations(
   uint32_t row,
   std::span<const std::pair<uint32_t, Symbol>> mutations
) {
   if (mutations.empty()) {
      return;
   }
   if (mutations_by_position.empty()) {
      mutations_by_position.resize(reference->length());
   }
   for (const auto& [position, symbol] : mutations) {
      RHYDB_ASSERT_LT(position, reference->length());
      RHYDB_ASSERT(symbol != reference->symbolAt(position));
      mutations_by_position[position].push_back(
         (uint32_t{symbolId<SymbolType>(symbol)} << 16U) | row
      );
   }
}

template <typename SymbolType>
void SequenceChunkBuilder<SymbolType>::addText(std::string_view sequence, uint32_t offset) {
   if (reference_text.empty()) {
      reference_text = reference->text();
   }
   const auto diff = diffAgainst(sequence, offset, *reference, reference_text);
   addRow(diff.coverage, diff.mutations.mutations);
}

template <typename SymbolType>
void SequenceChunkBuilder<SymbolType>::addNullRow() {
   coverage.addNullRow();
}

template <typename SymbolType>
SequenceChunk<SymbolType> SequenceChunkBuilder<SymbolType>::finish() && {
   VerticalSequenceIndexBuilder mutations_builder;
   std::vector<uint16_t> rows;
   for (uint32_t position = 0; position < mutations_by_position.size(); ++position) {
      auto& symbols_and_rows = mutations_by_position[position];
      if (symbols_and_rows.empty()) {
         continue;
      }
      // Ordered by symbol, and by row within a symbol, as the index stores them
      std::ranges::sort(symbols_and_rows);
      size_t begin = 0;
      while (begin < symbols_and_rows.size()) {
         const auto symbol = static_cast<uint8_t>(symbols_and_rows[begin] >> 16U);
         rows.clear();
         size_t end = begin;
         for (; end < symbols_and_rows.size() && (symbols_and_rows[end] >> 16U) == symbol; ++end) {
            rows.push_back(static_cast<uint16_t>(symbols_and_rows[end]));
         }
         mutations_builder.add(position, symbol, rows);
         begin = end;
      }
      std::vector<uint32_t>{}.swap(symbols_and_rows);
   }

   return SequenceChunk<SymbolType>{
      std::move(reference),
      share(std::move(mutations_builder).finish()),
      share(std::move(coverage).finish()),
   };
}

template <typename SymbolType>
SequenceChunk<SymbolType> SequenceChunkBuilder<SymbolType>::finishWithLocalReference(
   std::span<const std::shared_ptr<const SequenceReference<SymbolType>>> known_references
) && {
   SequenceChunk<SymbolType> chunk = std::move(*this).finish();
   const auto replacements = mostCommonSymbols(chunk);
   if (replacements.empty()) {
      return chunk;
   }
   auto local_reference = chunk.reference().withSymbolsReplaced(replacements);
   const auto known = std::ranges::find_if(known_references, [&](const auto& reference) {
      return *reference == *local_reference;
   });
   if (known != known_references.end()) {
      local_reference = *known;
   }
   return chunk.rebasedOnto(std::move(local_reference));
}

template <typename SymbolType>
std::vector<typename SequenceReference<SymbolType>::SymbolAt> mostCommonSymbols(
   const SequenceChunk<SymbolType>& chunk
) {
   using Symbol = SymbolType::Symbol;
   const SequenceReference<SymbolType>& reference = chunk.reference();
   SymbolCounts<SymbolType> counts{reference.length()};
   addSymbolCounts(chunk, counts);

   const auto reference_symbols = reference.symbols();
   std::vector<typename SequenceReference<SymbolType>::SymbolAt> replacements;
   for (uint32_t position = 0; position < reference.length(); ++position) {
      const Symbol current_symbol = reference_symbols[position];
      Symbol best_symbol = current_symbol;
      uint32_t best_count = counts.at(current_symbol, position);
      for (const Symbol symbol : SymbolType::SYMBOLS) {
         if (counts.at(symbol, position) > best_count) {
            best_symbol = symbol;
            best_count = counts.at(symbol, position);
         }
      }
      if (best_symbol != current_symbol) {
         replacements.emplace_back(position, best_symbol);
      }
   }
   return replacements;
}

template class SequenceReference<Nucleotide>;
template class SequenceReference<AminoAcid>;
template class SequenceChunk<Nucleotide>;
template class SequenceChunk<AminoAcid>;
template class SequenceChunkBuilder<Nucleotide>;
template class SequenceChunkBuilder<AminoAcid>;
template std::vector<SequenceReference<Nucleotide>::SymbolAt> mostCommonSymbols(
   const SequenceChunk<Nucleotide>& chunk
);
template std::vector<SequenceReference<AminoAcid>::SymbolAt> mostCommonSymbols(
   const SequenceChunk<AminoAcid>& chunk
);

}  // namespace rhydb::storage::sequence
