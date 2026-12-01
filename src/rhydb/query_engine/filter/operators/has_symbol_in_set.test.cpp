#include "rhydb/query_engine/filter/operators/has_symbol_in_set.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/storage/column/row_layout.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

using rhydb::Nucleotide;
using HasSymbolInSet = rhydb::query_engine::filter::operators::HasSymbolInSet<Nucleotide>;
using rhydb::query_engine::filter::operators::Predicate;
using rhydb::storage::column::RowId;
using rhydb::storage::sequence::MissingRange;
using SequenceChunk = rhydb::storage::sequence::SequenceChunk<Nucleotide>;
using SequenceChunkBuilder = rhydb::storage::sequence::SequenceChunkBuilder<Nucleotide>;
using SequenceReference = rhydb::storage::sequence::SequenceReference<Nucleotide>;
using SymbolSet = rhydb::storage::sequence::SymbolSet<Nucleotide>;

namespace {

Nucleotide::Symbol symbolOf(char character) {
   return Nucleotide::charToSymbol(character).value();
}

/// A chunk and the texts of its rows (nullopt for a null row)
struct ChunkAndTexts {
   std::shared_ptr<const SequenceChunk> chunk;
   std::vector<std::optional<std::string>> texts;
};

/// Rows over `reference` that cover all, some or none of the positions, mutated rows, a null row,
/// and a covered row storing the missing symbol at position 1
ChunkAndTexts chunkOver(const std::string& reference) {
   SequenceChunkBuilder builder{SequenceReference::create(reference)};
   std::vector<std::optional<std::string>> texts;
   for (const std::string text : {"ACGT", "TCGA", "-CGA", "NCGN", "AGRT"}) {
      builder.addText(text);
      texts.emplace_back(text);
   }
   builder.addText("CG", 1);
   texts.emplace_back("NCGN");
   builder.addNullRow();
   texts.emplace_back(std::nullopt);
   const std::vector<std::pair<uint32_t, Nucleotide::Symbol>> stores_missing{{1, symbolOf('N')}};
   builder.addRow(0, 4, std::span<const MissingRange>{}, stores_missing);
   std::string stored_missing_text = reference;
   stored_missing_text[1] = 'N';
   texts.emplace_back(std::move(stored_missing_text));
   return {
      .chunk = std::make_shared<const SequenceChunk>(std::move(builder).finish()),
      .texts = std::move(texts),
   };
}

/// Expects `predicate` to select exactly the rows whose text (nullopt for a null row) `selects`,
/// both row by row (`match`) and in bulk (`makeChunk`)
void expectSelects(
   const Predicate& predicate,
   const std::vector<ChunkAndTexts>& chunks_and_texts,
   const std::function<bool(const std::optional<std::string>&)>& selects
) {
   for (size_t chunk_id = 0; chunk_id < chunks_and_texts.size(); ++chunk_id) {
      const auto& texts = chunks_and_texts[chunk_id].texts;
      const auto rows =
         predicate.makeChunk(static_cast<uint16_t>(chunk_id), static_cast<uint32_t>(texts.size()));
      for (size_t row = 0; row < texts.size(); ++row) {
         SCOPED_TRACE(::testing::Message() << "chunk " << chunk_id << ", row " << row);
         const RowId row_id{
            .chunk_id = static_cast<uint16_t>(chunk_id),
            .row_in_chunk = static_cast<uint16_t>(row),
         };
         EXPECT_EQ(predicate.match(row_id), selects(texts[row]));
         EXPECT_EQ(rows.contains(row_id.row_in_chunk), selects(texts[row]));
      }
   }
}

}  // namespace

// `match` (used row by row, e.g. on a small child result) agrees with `makeChunk` (used in bulk)
// and with the texts, for chunks with different local references, with and without null rows,
// and negated.
TEST(HasSymbolInSet, matchAgreesWithTheChunkEvaluationAcrossLocalReferences) {
   const std::vector<ChunkAndTexts> chunks_and_texts{chunkOver("ACGT"), chunkOver("TCGA")};
   std::vector<std::shared_ptr<const SequenceChunk>> chunks;
   chunks.reserve(chunks_and_texts.size());
   for (const auto& chunk_and_texts : chunks_and_texts) {
      chunks.push_back(chunk_and_texts.chunk);
   }
   for (const std::string symbol_chars : {"", "A", "N", "AN", "TC-", "-NRG"}) {
      SymbolSet symbols;
      for (const char symbol : symbol_chars) {
         symbols.add(symbolOf(symbol));
      }
      for (uint32_t position = 0; position < 4; ++position) {
         for (const bool with_null_rows : {false, true}) {
            SCOPED_TRACE(
               ::testing::Message() << "symbols '" << symbol_chars << "' at " << position
                                    << (with_null_rows ? ", with null rows" : "")
            );
            const auto selects = [&](const std::optional<std::string>& text) {
               return text.has_value() ? symbol_chars.contains((*text)[position]) : with_null_rows;
            };
            const HasSymbolInSet predicate{chunks, position, symbols, with_null_rows};
            expectSelects(predicate, chunks_and_texts, selects);
            expectSelects(*predicate.negate(), chunks_and_texts, [&](const auto& text) {
               return !selects(text);
            });
         }
      }
   }
}
