#include "rhydb/query_engine/filter/operators/row_set_plan_operators.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <roaring/roaring.hh>

#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/storage/column/row_layout.h"
#include "rhydb/storage/sequence/row_set_plan.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

namespace rhydb::query_engine::filter::operators {
namespace {

using storage::column::RowId;
using storage::column::RowLayout;
using storage::sequence::MissingRange;
using Chunk = storage::sequence::SequenceChunk<Nucleotide>;
using ChunkGroup = storage::sequence::ChunkGroup<Nucleotide>;
using RowSetLeaf = storage::sequence::RowSetLeaf<Nucleotide>;
using SymbolSet = storage::sequence::SymbolSet<Nucleotide>;

Nucleotide::Symbol symbolOf(char character) {
   return Nucleotide::charToSymbol(character).value();
}

SymbolSet symbolsOf(const std::string& symbol_chars) {
   SymbolSet symbols;
   for (const char symbol : symbol_chars) {
      symbols.add(symbolOf(symbol));
   }
   return symbols;
}

/// A chunk and the texts of its rows (nullopt for a null row)
struct ChunkAndTexts {
   std::shared_ptr<const Chunk> chunk;
   std::vector<std::optional<std::string>> texts;
};

/// Rows over `reference` that cover all, some or none of the positions, mutated rows, a null row,
/// and a covered row storing the missing symbol at position 1
ChunkAndTexts chunkOver(const std::string& reference) {
   storage::sequence::SequenceChunkBuilder<Nucleotide> builder{
      storage::sequence::SequenceReference<Nucleotide>::create(reference)
   };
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
      .chunk = std::make_shared<const Chunk>(std::move(builder).finish()),
      .texts = std::move(texts),
   };
}

/// Two chunks with different local references
struct TwoChunks {
   std::vector<ChunkAndTexts> chunks_and_texts{chunkOver("ACGT"), chunkOver("TCGA")};
   std::vector<std::shared_ptr<const Chunk>> chunks{
      chunks_and_texts[0].chunk,
      chunks_and_texts[1].chunk,
   };
   RowLayout row_layout =
      RowLayout::of(chunks_and_texts[0].texts.size(), chunks_and_texts[1].texts.size());

   /// The row ids of the rows whose text (nullopt for a null row) `selects`
   template <typename Selects>
   [[nodiscard]] roaring::Roaring rowsWhere(const Selects& selects) const {
      roaring::Roaring result;
      for (uint32_t chunk_id = 0; chunk_id < chunks_and_texts.size(); ++chunk_id) {
         const auto& texts = chunks_and_texts[chunk_id].texts;
         for (uint32_t row = 0; row < texts.size(); ++row) {
            if (selects(texts[row])) {
               result.add((chunk_id << 16U) | row);
            }
         }
      }
      return result;
   }
};

/// Expects the plan of `symbol_chars` at `position` to select the rows by their texts, also negated
void expectSelectsByText(
   const TwoChunks& two_chunks,
   const std::string& symbol_chars,
   uint32_t position,
   bool with_null_rows
) {
   SCOPED_TRACE(
      ::testing::Message() << "symbols '" << symbol_chars << "' at " << position
                           << " with null rows " << with_null_rows
   );
   const auto expected = two_chunks.rowsWhere([&](const std::optional<std::string>& text) {
      return text.has_value() ? symbol_chars.contains((*text)[position]) : with_null_rows;
   });
   const auto plan = storage::sequence::planSymbolsAt<Nucleotide>(
      two_chunks.chunks, position, symbolsOf(symbol_chars), with_null_rows
   );
   auto compiled = compileRowSetPlan(plan, two_chunks.row_layout);
   EXPECT_EQ(compiled->evaluate().toRoaring(), expected) << plan.toString();
   const auto negated = Operator::negate(std::move(compiled));
   EXPECT_EQ(negated->evaluate().toRoaring(), two_chunks.rowsWhere([](const auto& /*text*/) {
      return true;
   }) - expected);
}

/// Expects `predicate.match` to agree with `predicate.makeChunk` on every row
void expectMatchAgreesWithMakeChunk(const Predicate& predicate, const RowLayout& row_layout) {
   for (size_t chunk_index = 0; chunk_index < row_layout.numChunks(); ++chunk_index) {
      const auto chunk_id = static_cast<uint16_t>(chunk_index);
      const uint32_t chunk_size = row_layout.chunkSize(chunk_id);
      const auto rows = predicate.makeChunk(chunk_id, chunk_size);
      for (uint32_t row = 0; row < chunk_size; ++row) {
         const auto row_in_chunk = static_cast<uint16_t>(row);
         EXPECT_EQ(
            predicate.match(RowId{.chunk_id = chunk_id, .row_in_chunk = row_in_chunk}),
            rows.contains(row_in_chunk)
         ) << predicate.toString()
           << ", chunk " << chunk_id << ", row " << row;
      }
   }
}

}  // namespace

// The compiled plan selects the rows by their texts across chunks with different local references,
// with and without null rows, and negated.
TEST(CompileRowSetPlan, selectsTheRowsWithTheSymbolsAcrossLocalReferences) {
   const TwoChunks two_chunks;
   for (const std::string symbol_chars : {"", "A", "N", "AN", "TC-", "-NRG", "ACGT-N"}) {
      for (uint32_t position = 0; position < 4; ++position) {
         for (const bool with_null_rows : {false, true}) {
            expectSelectsByText(two_chunks, symbol_chars, position, with_null_rows);
         }
      }
   }
}

// A leaf's row by row `match` (used by `Selection` on a small child result) agrees with its chunk
// evaluation (`makeChunk`), also negated and on the chunks outside the leaf's group.
TEST(RowSetLeafPredicate, matchAgreesWithTheChunkEvaluation) {
   const TwoChunks two_chunks;
   const std::vector<std::shared_ptr<const ChunkGroup>> groups{
      std::make_shared<const ChunkGroup>(two_chunks.chunks),
      std::make_shared<const ChunkGroup>(
         std::vector<std::shared_ptr<const Chunk>>{nullptr, two_chunks.chunks[1]}
      ),
   };
   for (const auto kind : {
           RowSetLeaf::Kind::ALL_ROWS,
           RowSetLeaf::Kind::NULL_ROWS,
           RowSetLeaf::Kind::STORED_ROWS_WITH,
           RowSetLeaf::Kind::COVERED_ROWS,
        }) {
      for (const auto& group : groups) {
         for (uint32_t position = 0; position < 4; ++position) {
            const RowSetLeaf leaf{
               .kind = kind,
               .chunks = group,
               .position = position,
               .symbols = symbolsOf("ATN-"),
            };
            for (const bool negated : {false, true}) {
               expectMatchAgreesWithMakeChunk(
                  RowSetLeafPredicate<Nucleotide>{leaf, negated}, two_chunks.row_layout
               );
            }
         }
      }
   }
}

}  // namespace rhydb::query_engine::filter::operators
