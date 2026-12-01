#include "rhydb/storage/sequence/sequence_chunk.h"

#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <tuple>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <boost/archive/binary_iarchive.hpp>
#include <boost/archive/binary_oarchive.hpp>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/buffer.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/roaring_util/roaring_container.h"
#include "rhydb/storage/column/row_compaction.h"
#include "rhydb/storage/column/row_layout.h"
#include "rhydb/storage/sequence/sequence_chunk_algorithms.h"

namespace rhydb::storage::sequence {

namespace {

using roaring_util::RoaringContainer;
using roaring_util::RoaringContainerView;
using Symbol = Nucleotide::Symbol;

RoaringContainer containerOf(const std::vector<uint16_t>& rows) {
   auto result = RoaringContainer::withCapacity(static_cast<int32_t>(rows.size()));
   for (const uint16_t row : rows) {
      result.add(row);
   }
   return result;
}

std::vector<uint16_t> valuesOf(RoaringContainerView view) {
   return {view.begin(), RoaringContainerView::end()};
}

std::vector<uint16_t> allRows(uint32_t num_rows) {
   std::vector<uint16_t> rows;
   rows.reserve(num_rows);
   for (uint32_t row = 0; row < num_rows; ++row) {
      rows.push_back(static_cast<uint16_t>(row));
   }
   return rows;
}

/// The texts of `rows` of `chunk`
template <typename SymbolType>
std::vector<std::string> reconstruct(
   const SequenceChunk<SymbolType>& chunk,
   const std::vector<uint16_t>& rows
) {
   const auto container = containerOf(rows);
   return reconstructSequences(chunk, RoaringContainerView{container});
}

template <typename SymbolType>
std::vector<std::string> reconstructAll(const SequenceChunk<SymbolType>& chunk) {
   return reconstruct(chunk, allRows(chunk.numRows()));
}

/// Random rows over a random reference: each row is a run of a random variant of the reference (the
/// same for all rows, so the rows' most common symbols differ from the reference) at an offset,
/// with mutations (including gaps and ambiguous symbols) and runs of missing symbols, or null. The
/// expected texts carry the missing symbol wherever a row does not cover a position. With
/// `local_reference`, the chunk is stored against its own local reference
/// (`finishWithLocalReference`), otherwise against the random reference.
struct RandomRows {
   std::string reference;
   /// nullopt for a null row
   std::vector<std::optional<std::string>> texts;
   std::shared_ptr<const SequenceReference<Nucleotide>> shared_reference;
   SequenceChunk<Nucleotide> chunk;

   // NOLINTNEXTLINE(readability-function-cognitive-complexity)
   static RandomRows nucleotides(
      uint32_t seed,
      uint32_t num_rows,
      uint32_t length,
      bool local_reference = false
   ) {
      std::mt19937 random{seed};  // NOLINT(bugprone-random-generator-seed): reproducible
      const std::string bases = "ACGT";
      const std::string mutation_symbols = "ACGT-RY";
      std::string reference;
      for (uint32_t position = 0; position < length; ++position) {
         reference.push_back(bases[random() % bases.size()]);
      }
      std::string variant = reference;
      for (uint32_t position = 0; position < length; ++position) {
         if (random() % 5 == 0) {
            variant[position] = "ACGT-"[random() % 5];
         }
      }
      auto shared_reference = SequenceReference<Nucleotide>::create(reference);
      SequenceChunkBuilder<Nucleotide> builder{shared_reference};
      std::vector<std::optional<std::string>> texts;
      for (uint32_t row = 0; row < num_rows; ++row) {
         if (random() % 13 == 0) {
            builder.addNullRow();
            texts.emplace_back(std::nullopt);
            continue;
         }
         const uint32_t start = random() % 3 == 0 ? random() % (length / 4) : 0;
         const uint32_t end = random() % 3 == 0 ? length - (random() % (length / 4)) : length;
         std::string text = random() % 4 == 0 ? reference : variant;
         for (uint32_t position = 0; position < length; ++position) {
            if (random() % 10 == 0) {
               text[position] = mutation_symbols[random() % mutation_symbols.size()];
            }
         }
         if (random() % 4 == 0) {
            const uint32_t begin = random() % length;
            const uint32_t run_end =
               std::min(length, begin + 1 + static_cast<uint32_t>(random() % 20));
            for (uint32_t position = begin; position < run_end; ++position) {
               text[position] = 'N';
            }
         }
         builder.addText(std::string_view{text}.substr(start, end - start), start);
         for (uint32_t position = 0; position < length; ++position) {
            if (position < start || position >= end) {
               text[position] = 'N';
            }
         }
         texts.emplace_back(std::move(text));
      }
      auto chunk = local_reference ? std::move(builder).finishWithLocalReference({})
                                   : std::move(builder).finish();
      if (local_reference) {
         shared_reference = chunk.sharedReference();
         reference = shared_reference->text();
      }
      return RandomRows{
         .reference = std::move(reference),
         .texts = std::move(texts),
         .shared_reference = std::move(shared_reference),
         .chunk = std::move(chunk),
      };
   }

   [[nodiscard]] std::string expectedText(uint16_t row) const {
      return texts[row].value_or(std::string(reference.size(), 'N'));
   }

   [[nodiscard]] std::vector<std::string> expectedTexts(const std::vector<uint16_t>& rows) const {
      std::vector<std::string> result;
      result.reserve(rows.size());
      for (const uint16_t row : rows) {
         result.push_back(expectedText(row));
      }
      return result;
   }
};

/// Every 3rd row plus a few at the ends: a selection in which some rows are skipped
std::vector<uint16_t> someRows(uint32_t num_rows) {
   std::vector<uint16_t> rows;
   rows.reserve(num_rows);
   for (uint32_t row = 0; row < num_rows; ++row) {
      if (row % 3 == 0 || row + 2 >= num_rows) {
         rows.push_back(static_cast<uint16_t>(row));
      }
   }
   return rows;
}

}  // namespace

TEST(SequenceReference, mapsSymbolsAndRejectsIllegalCharacters) {
   const auto reference = SequenceReference<Nucleotide>::create("AC-N");
   EXPECT_EQ(reference->length(), 4);
   EXPECT_EQ(reference->symbolAt(1), Symbol::C);
   EXPECT_EQ(reference->symbolAt(2), Symbol::GAP);
   EXPECT_THROW((void)SequenceReference<Nucleotide>::create("ACJ"), std::invalid_argument);
   EXPECT_THROW((void)SequenceReference<AminoAcid>::create("M1"), std::invalid_argument);

   const auto replaced =
      reference->withSymbolsReplaced(std::vector<std::pair<uint32_t, Symbol>>{{0, Symbol::T}});
   EXPECT_EQ(replaced->text(), "TC-N");
   EXPECT_EQ(reference->text(), "AC-N");
}

// A reference is spelled as its symbols are written, so reconstructed texts agree with
// `symbolsAt`, and a lowercase missing symbol in the reference is recognized as such.
TEST(SequenceReference, normalizesTheSpellingOfItsText) {
   const auto reference = SequenceReference<Nucleotide>::create("acgun");
   EXPECT_EQ(reference->text(), "ACGTN");
   EXPECT_TRUE(reference->containsMissingSymbol());
   EXPECT_FALSE(SequenceReference<Nucleotide>::create("ACGT")->containsMissingSymbol());
   EXPECT_EQ(SequenceReference<AminoAcid>::create("mx")->text(), "MX");
   // A derived reference knows whether it has the missing symbol, too
   using SymbolAt = SequenceReference<Nucleotide>::SymbolAt;
   const auto without_missing =
      reference->withSymbolsReplaced(std::vector<SymbolAt>{{4, Symbol::A}});
   EXPECT_FALSE(without_missing->containsMissingSymbol());
   EXPECT_TRUE(without_missing->withSymbolsReplaced(
                                 std::vector<SymbolAt>{{0, Symbol::N}}
   )->containsMissingSymbol());

   SequenceChunkBuilder<Nucleotide> builder{reference};
   builder.addText("acgun");
   builder.addText("ACGTN");
   const auto chunk = std::move(builder).finish();
   EXPECT_EQ(reconstructAll(chunk), (std::vector<std::string>{"ACGTN", "ACGTN"}));
   const auto all = containerOf(allRows(2));
   for (uint32_t position = 0; position < 5; ++position) {
      std::vector<char> symbols(2);
      symbolsAt(chunk, position, RoaringContainerView{all}, symbols);
      EXPECT_EQ(symbols, std::vector<char>(2, "ACGTN"[position]));
   }
   // The trailing 'n' is not covered
   EXPECT_TRUE(coveredRows(chunk, 4).empty());
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(SequenceReference, storesOnlyTheDifferencesFromItsBase) {
   using SymbolAt = SequenceReference<Nucleotide>::SymbolAt;
   using Differences = std::vector<SymbolAt>;
   const auto symbol_at = [](uint32_t position, char symbol) {
      return SymbolAt{position, Nucleotide::charToSymbol(symbol).value()};
   };
   const auto base = SequenceReference<Nucleotide>::create("ACGTACGT");
   const auto derived =
      base->withSymbolsReplaced(Differences{symbol_at(1, 'T'), symbol_at(6, 'A')});
   EXPECT_EQ(derived->text(), "ATGTACAT");
   for (uint32_t position = 0; position < 8; ++position) {
      EXPECT_EQ(derived->symbolAt(position), symbol_at(position, "ATGTACAT"[position]).second);
   }
   EXPECT_EQ(derived->differencesFrom(*base), (Differences{symbol_at(1, 'T'), symbol_at(6, 'A')}));
   EXPECT_EQ(base->differencesFrom(*derived), (Differences{symbol_at(1, 'C'), symbol_at(6, 'G')}));
   EXPECT_LE(derived->differencesSizeInBytes(), 2 * sizeof(SymbolAt));
   std::string written(8, '?');
   derived->writeText(written.data());
   EXPECT_EQ(written, "ATGTACAT");

   // Replacing a derived reference's symbols merges them into its differences, and a position
   // that carries the base symbol again is no difference anymore
   const auto twice =
      derived->withSymbolsReplaced(Differences{symbol_at(0, '-'), symbol_at(1, 'C')});
   EXPECT_EQ(twice->text(), "-CGTACAT");
   EXPECT_EQ(twice->differencesFrom(*base), (Differences{symbol_at(0, '-'), symbol_at(6, 'A')}));

   // Equality compares the symbols, whatever the base
   EXPECT_EQ(*derived, *SequenceReference<Nucleotide>::create("ATGTACAT"));
   EXPECT_FALSE(*derived == *base);
   EXPECT_EQ(*base->withSymbolsReplaced({}), *base);
}

namespace {

// The chunks are stored against the random reference, or against their own local reference.
class SequenceChunkWithReference : public ::testing::TestWithParam<bool> {};

}  // namespace

INSTANTIATE_TEST_SUITE_P(
   SequenceChunk,
   SequenceChunkWithReference,
   ::testing::Bool(),
   [](const auto& info) { return info.param ? "local" : "given"; }
);

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_P(SequenceChunkWithReference, reconstructsTheTextsOfAllOrSelectedRows) {
   const auto rows = RandomRows::nucleotides(1, 300, 120, GetParam());
   ASSERT_EQ(rows.chunk.numRows(), 300);
   for (const auto& selected : {allRows(300), someRows(300), std::vector<uint16_t>{}}) {
      const auto expected = rows.expectedTexts(selected);
      EXPECT_EQ(reconstruct(rows.chunk, selected), expected);

      // Into one contiguous buffer
      const auto container = containerOf(selected);
      std::string contiguous(selected.size() * 120, '\0');
      reconstructSequences(rows.chunk, RoaringContainerView{container}, contiguous);
      std::string expected_contiguous;
      for (const auto& text : expected) {
         expected_contiguous += text;
      }
      EXPECT_EQ(contiguous, expected_contiguous);
      EXPECT_THROW(
         reconstructSequences(
            rows.chunk, RoaringContainerView{container}, std::span{contiguous.data(), 1}
         ),
         std::runtime_error
      );
   }
}

TEST(SequenceChunk, reconstructsEveryNucleotideAndAminoAcidSymbol) {
   auto expect_every_symbol = []<typename SymbolType> {
      SequenceChunkBuilder<SymbolType> builder{SequenceReference<SymbolType>::create("A")};
      std::vector<std::string> expected;
      for (const auto symbol : SymbolType::SYMBOLS) {
         expected.emplace_back(1, SymbolType::symbolToChar(symbol));
         builder.addText(expected.back());
      }
      EXPECT_EQ(reconstructAll(std::move(builder).finish()), expected);
   };
   expect_every_symbol.template operator()<Nucleotide>();
   expect_every_symbol.template operator()<AminoAcid>();
}

TEST(SequenceChunk, builderRejectsSequencesThatDoNotFit) {
   SequenceChunkBuilder<Nucleotide> builder{SequenceReference<Nucleotide>::create("ACGT")};
   EXPECT_THROW(builder.addText("ACGTA"), std::invalid_argument);
   EXPECT_THROW(builder.addText("ACG", 2), std::invalid_argument);
   // The end would wrap to 0 with a 32-bit `size_t`.
   EXPECT_THROW(builder.addText("A", UINT32_MAX), std::invalid_argument);
   EXPECT_THROW(builder.addText("AJ"), std::invalid_argument);
}

// Every per-position algorithm, at every position and for several selections, against the texts
// the rows were built from.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_P(SequenceChunkWithReference, perPositionAlgorithmsMatchTheTexts) {
   constexpr uint32_t NUM_ROWS = 500;
   constexpr uint32_t LENGTH = 80;
   const auto rows = RandomRows::nucleotides(4, NUM_ROWS, LENGTH, GetParam());
   auto symbol_of = [](char character) { return Nucleotide::charToSymbol(character).value(); };
   auto is_covered = [&](uint16_t row, uint32_t position) {
      return rows.texts[row].has_value() && rows.expectedText(row)[position] != 'N';
   };

   // The stored symbols are the rows differing from the reference.
   for (uint32_t position = 0; position < LENGTH; ++position) {
      std::vector<std::vector<uint16_t>> expected(Nucleotide::COUNT);
      for (uint16_t row = 0; row < NUM_ROWS; ++row) {
         const char symbol = rows.expectedText(row)[position];
         if (is_covered(row, position) && symbol != rows.reference[position]) {
            expected[symbolId<Nucleotide>(symbol_of(symbol))].push_back(row);
         }
      }
      std::vector<std::vector<uint16_t>> actual(Nucleotide::COUNT);
      for (const auto& [symbol, stored] : storedSymbolsAt(rows.chunk, position)) {
         actual[symbolId<Nucleotide>(symbol)] = valuesOf(stored);
      }
      ASSERT_EQ(actual, expected) << "position " << position;
   }

   for (const auto& selected :
        {allRows(NUM_ROWS), someRows(NUM_ROWS), std::vector<uint16_t>{7, 99}}) {
      const auto container = containerOf(selected);
      const RoaringContainerView selection{container};
      SymbolCounts<Nucleotide> expected_counts{LENGTH};
      for (uint32_t position = 0; position < LENGTH; ++position) {
         SCOPED_TRACE(::testing::Message() << selected.size() << " rows at " << position);
         std::vector<char> symbols(selected.size());
         symbolsAt(rows.chunk, position, selection, symbols);
         std::vector<uint16_t> expected_covered;
         for (size_t index = 0; index < selected.size(); ++index) {
            const uint16_t row = selected[index];
            const char symbol = rows.expectedText(row)[position];
            ASSERT_EQ(symbols[index], symbol) << "row " << row;
            if (is_covered(row, position)) {
               expected_covered.push_back(row);
               ++expected_counts.at(symbol_of(symbol), position);
            }
         }
         ASSERT_EQ(
            valuesOf(RoaringContainerView{coveredRows(rows.chunk, position, selection)}),
            expected_covered
         );

         for (const std::string symbol_chars : {"A", "N", "AN", "C-", "-NRY"}) {
            SymbolSet<Nucleotide> set;
            std::vector<uint16_t> expected;
            for (const char symbol : symbol_chars) {
               set.add(symbol_of(symbol));
            }
            for (const uint16_t row : selected) {
               if (
                  rows.texts[row].has_value() &&
                  symbol_chars.contains(rows.expectedText(row)[position])
               ) {
                  expected.push_back(row);
               }
            }
            ASSERT_EQ(
               valuesOf(
                  RoaringContainerView{rowsWithSymbolsAt(rows.chunk, position, set, selection)}
               ),
               expected
            ) << "symbols "
              << symbol_chars;
         }

         // The symbol groups partition the selected rows; null rows form a group of their own.
         const auto groups = groupRowsBySymbolAt(rows.chunk, position, selection);
         std::vector<int> group_of_row(NUM_ROWS, -1);
         if (groups.every_row_symbol.has_value()) {
            for (const uint16_t row : selected) {
               group_of_row[row] = symbolId<Nucleotide>(*groups.every_row_symbol);
            }
         }
         for (const auto& [symbol, group_rows] : groups.groups) {
            for (const uint16_t row : group_rows) {
               if (selection.contains(row)) {
                  ASSERT_EQ(group_of_row[row], -1) << "row " << row << " in two groups";
                  group_of_row[row] = symbolId<Nucleotide>(symbol);
               }
            }
         }
         if (groups.null_rows.has_value()) {
            for (const uint16_t row : *groups.null_rows) {
               if (selection.contains(row)) {
                  group_of_row[row] = Nucleotide::COUNT;
               }
            }
         }
         for (const uint16_t row : selected) {
            ASSERT_EQ(
               group_of_row[row],
               rows.texts[row].has_value()
                  ? symbolId<Nucleotide>(symbol_of(rows.expectedText(row)[position]))
                  : Nucleotide::COUNT
            ) << "row "
              << row;
         }
      }

      SymbolCounts<Nucleotide> counts{LENGTH};
      addSymbolCounts(rows.chunk, selection, counts);
      for (const auto symbol : Nucleotide::SYMBOLS) {
         for (uint32_t position = 0; position < LENGTH; ++position) {
            ASSERT_EQ(counts.at(symbol, position), expected_counts.at(symbol, position))
               << "symbol " << Nucleotide::symbolToChar(symbol) << " position " << position;
         }
      }
   }
}

// The algorithms index the chunk's coverage by row, so a selection beyond the chunk is rejected.
TEST(SequenceChunk, algorithmsRejectRowsOutsideTheChunk) {
   const auto rows = RandomRows::nucleotides(13, 3, 20);
   const auto outside = containerOf({1, 3});
   const RoaringContainerView view{outside};
   SymbolCounts<Nucleotide> counts{rows.reference.size()};
   std::vector<char> symbols(2);
   EXPECT_THROW(std::ignore = reconstructSequences(rows.chunk, view), std::runtime_error);
   EXPECT_THROW(symbolsAt(rows.chunk, 0, view, symbols), std::runtime_error);
   EXPECT_THROW(std::ignore = coveredRows(rows.chunk, 0, view), std::runtime_error);
   EXPECT_THROW(
      std::ignore = rowsWithSymbolsAt(rows.chunk, 0, SymbolSet<Nucleotide>{}, view),
      std::runtime_error
   );
   EXPECT_THROW(addSymbolCounts(rows.chunk, view, counts), std::runtime_error);
   EXPECT_THROW(std::ignore = groupRowsBySymbolAt(rows.chunk, 0, view), std::runtime_error);
}

TEST(SequenceChunk, symbolGroupsCollapseAChunkWhoseRowsAllCarryTheSameSymbol) {
   SequenceChunkBuilder<Nucleotide> builder{SequenceReference<Nucleotide>::create("ACGT")};
   builder.addText("ACGT");
   builder.addText("ACG", 0);
   builder.addText("ACGT");
   const auto chunk = std::move(builder).finish();
   const auto all = containerOf(allRows(3));
   EXPECT_EQ(groupRowsBySymbolAt(chunk, 1, RoaringContainerView{all}).every_row_symbol, Symbol::C);
   EXPECT_FALSE(groupRowsBySymbolAt(chunk, 3, RoaringContainerView{all}).every_row_symbol);
}

// A covered row may store the missing symbol explicitly; it belongs to the missing symbol's group
// only, not also to the reference symbol's.
TEST(SequenceChunk, symbolGroupsPutACoveredRowStoringTheMissingSymbolIntoItsGroupOnly) {
   SequenceChunkBuilder<Nucleotide> builder{SequenceReference<Nucleotide>::create("AC")};
   builder.addText("AC");
   const std::vector<std::pair<uint32_t, Symbol>> stores_missing{{0, Symbol::N}};
   builder.addRow(0, 2, std::span<const MissingRange>{}, stores_missing);
   builder.addText("C", 1);
   builder.addNullRow();
   const auto chunk = std::move(builder).finish();
   ASSERT_EQ(reconstructAll(chunk), (std::vector<std::string>{"AC", "NC", "NC", "NN"}));

   const auto all = containerOf(allRows(4));
   const auto groups = groupRowsBySymbolAt(chunk, 0, RoaringContainerView{all});
   std::map<Symbol, std::vector<uint16_t>> actual;
   for (const auto& [symbol, rows] : groups.groups) {
      actual[symbol] = valuesOf(rows.view());
   }
   EXPECT_EQ(
      actual,
      (std::map<Symbol, std::vector<uint16_t>>{
         {Symbol::A, {0}},
         {Symbol::N, {1, 2}},
      })
   );
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(SequenceChunk, rebasingOntoAnotherReferenceKeepsTheTexts) {
   const auto rows = RandomRows::nucleotides(8, 300, 100);
   std::string other_text = rows.reference;
   std::mt19937 random{8};  // NOLINT(bugprone-random-generator-seed): reproducible
   for (uint32_t position = 0; position < 100; position += 1 + (random() % 4)) {
      other_text[position] = "ACGT-"[random() % 5];
   }
   const auto other = SequenceReference<Nucleotide>::create(other_text);
   const auto rebased = rows.chunk.rebasedOnto(other);
   EXPECT_EQ(rebased.sharedReference(), other);
   EXPECT_EQ(reconstructAll(rebased), rows.expectedTexts(allRows(300)));
   // Nothing is stored where a row carries the reference symbol
   for (uint32_t position = 0; position < 100; ++position) {
      for (const auto& [symbol, stored] : storedSymbolsAt(rebased, position)) {
         EXPECT_NE(symbol, other->symbolAt(position));
      }
   }
   // Rebasing back yields the original vertical index
   const auto back = rebased.rebasedOnto(rows.shared_reference);
   EXPECT_EQ(reconstructAll(back), rows.expectedTexts(allRows(300)));
   EXPECT_EQ(back.mutations().entries().size(), rows.chunk.mutations().entries().size());
   // Rebasing onto the same reference shares everything
   EXPECT_EQ(
      rows.chunk.rebasedOnto(rows.shared_reference).mutationsBuffer(), rows.chunk.mutationsBuffer()
   );
   // Rebasing shares the coverage
   EXPECT_EQ(rebased.coverageBuffer(), rows.chunk.coverageBuffer());
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(SequenceChunk, compactionRemovesTheDeletedRows) {
   const auto rows = RandomRows::nucleotides(9, 200, 60);
   const auto layout = column::RowLayout::of(200);
   roaring::Roaring deleted_rows;
   for (uint32_t row = 0; row < 200; row += 4) {
      deleted_rows.add(row);
   }
   deleted_rows.add(199);
   const column::RowCompaction compaction{layout, Bitmap{&deleted_rows}};
   const auto compacted = rows.chunk.compacted(compaction, 0);

   std::vector<uint16_t> remaining;
   for (uint16_t row = 0; row < 200; ++row) {
      if (!deleted_rows.contains(row)) {
         remaining.push_back(row);
      }
   }
   ASSERT_EQ(compacted.numRows(), remaining.size());
   EXPECT_EQ(reconstructAll(compacted), rows.expectedTexts(remaining));
   for (size_t new_row = 0; new_row < remaining.size(); ++new_row) {
      EXPECT_EQ(
         compacted.isNull(static_cast<uint16_t>(new_row)),
         !rows.texts[remaining[new_row]].has_value()
      );
   }
   // The buffers of the original chunk are left as they were
   EXPECT_EQ(reconstructAll(rows.chunk), rows.expectedTexts(allRows(200)));
}

TEST(SequenceChunk, copiesShareTheBuffersAndKeepThemAlive) {
   std::optional<RandomRows> rows = RandomRows::nucleotides(10, 50, 30);
   const SequenceChunk<Nucleotide> copy = rows->chunk;
   EXPECT_EQ(copy.mutationsBuffer(), rows->chunk.mutationsBuffer());
   EXPECT_EQ(copy.coverageBuffer(), rows->chunk.coverageBuffer());
   EXPECT_EQ(copy.mutations().entries().data(), rows->chunk.mutations().entries().data());
   EXPECT_EQ(copy.coverage().starts().data(), rows->chunk.coverage().starts().data());
   EXPECT_EQ(copy.nullRows().payload().data(), rows->chunk.nullRows().payload().data());
   EXPECT_EQ(copy.sharedReference(), rows->chunk.sharedReference());

   const auto expected = rows->expectedTexts(allRows(50));
   rows.reset();
   EXPECT_EQ(copy.mutationsBuffer().use_count(), 1);
   EXPECT_EQ(reconstructAll(copy), expected);
}

TEST(SequenceChunk, serializationRoundTripsTheBuffers) {
   const auto rows = RandomRows::nucleotides(11, 300, 80);
   std::stringstream buffer;
   {
      boost::archive::binary_oarchive output_archive(buffer);
      rows.chunk.save(output_archive);
   }
   boost::archive::binary_iarchive input_archive(buffer);
   const auto loaded = SequenceChunk<Nucleotide>::load(input_archive, rows.shared_reference);
   EXPECT_TRUE(
      std::ranges::equal(loaded.mutationsBuffer()->bytes(), rows.chunk.mutationsBuffer()->bytes())
   );
   EXPECT_TRUE(
      std::ranges::equal(loaded.coverageBuffer()->bytes(), rows.chunk.coverageBuffer()->bytes())
   );
   EXPECT_EQ(valuesOf(loaded.nullRows()), valuesOf(rows.chunk.nullRows()));
   EXPECT_EQ(reconstructAll(loaded), rows.expectedTexts(allRows(300)));
}

// Validation runs on `load`, and in debug builds already on construction.
TEST(SequenceChunk, rejectsPartsThatDoNotFitTogether) {
   const auto rows = RandomRows::nucleotides(12, 50, 40);
   // A shorter reference than the stored positions
   EXPECT_THROW(
      rows.chunk
         .withMutations(SequenceReference<Nucleotide>::create("ACGT"), rows.chunk.mutationsBuffer())
         .validate(),
      std::runtime_error
   );
   // In a chunk of row 0 and row 1, which misses position 1, against the reference symbol C at
   // position 1: a symbol stored for row 2, the reference symbol stored, a symbol id beyond the
   // alphabet, a symbol stored where the row is missing, and two symbols stored for one row
   const auto sym_a = symbolId<Nucleotide>(Symbol::A);
   const auto sym_g = symbolId<Nucleotide>(Symbol::G);
   using Stored = std::vector<std::pair<uint8_t, uint16_t>>;
   for (const auto& [stored, message] : std::vector<std::pair<Stored, std::string>>{
           {{{sym_a, 2}}, "is not a row"},
           {{{symbolId<Nucleotide>(Symbol::C), 0}}, "the reference symbol"},
           {{{uint8_t{Nucleotide::COUNT}, 0}}, "is not a nucleotide symbol"},
           {{{sym_a, 1}}, "row 1 stores a symbol at uncovered position 1"},
           {{{sym_a, 0}, {sym_g, 0}}, "a row stores two symbols at position 1"},
        }) {
      HorizontalCoverageIndexBuilder two_rows;
      two_rows.addRow(0, 4, std::span<const uint32_t>{});
      two_rows.addRow(0, 4, std::vector<uint32_t>{1});
      VerticalSequenceIndexBuilder mutations;
      for (const auto& [symbol, row] : stored) {
         mutations.add(1, symbol, std::vector<uint16_t>{row});
      }
      const auto mutations_buffer =
         std::make_shared<const common::Buffer>(std::move(mutations).finish());
      const auto coverage_buffer =
         std::make_shared<const common::Buffer>(std::move(two_rows).finish());
      // Validates on construction in debug builds, so the construction is part of the call.
      const auto validate = [&] {
         SequenceChunk<Nucleotide>{
            SequenceReference<Nucleotide>::create("ACGT"), mutations_buffer, coverage_buffer
         }
            .validate();
      };
      EXPECT_THAT(
         validate, testing::ThrowsMessage<std::runtime_error>(testing::HasSubstr(message))
      );
   }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(SequenceChunk, theLocalReferenceHasTheMostCommonCoveredSymbolAtEveryPosition) {
   const auto original = RandomRows::nucleotides(13, 400, 90);
   const auto rows = RandomRows::nucleotides(13, 400, 90, /*local_reference=*/true);
   EXPECT_NE(rows.reference, original.reference);
   for (uint32_t position = 0; position < 90; ++position) {
      std::vector<uint32_t> counts(Nucleotide::COUNT, 0);
      for (uint16_t row = 0; row < 400; ++row) {
         const char symbol = rows.expectedText(row)[position];
         if (symbol != 'N') {
            ++counts[static_cast<uint8_t>(Nucleotide::charToSymbol(symbol).value())];
         }
      }
      const auto original_symbol =
         static_cast<uint8_t>(Nucleotide::charToSymbol(original.reference[position]).value());
      // The first symbol with the highest count, unless the original reference symbol has it
      uint8_t expected = original_symbol;
      for (uint8_t symbol = 0; symbol < Nucleotide::COUNT; ++symbol) {
         if (counts[symbol] > counts[expected]) {
            expected = symbol;
         }
      }
      ASSERT_EQ(symbolId<Nucleotide>(rows.shared_reference->symbolAt(position)), expected)
         << "position " << position;
   }
   // Choosing again changes nothing
   EXPECT_TRUE(mostCommonSymbols(rows.chunk).empty());
}

TEST(SequenceChunk, finishingWithALocalReferenceSharesAKnownEqualReference) {
   auto make_builder = [] {
      SequenceChunkBuilder<Nucleotide> builder{SequenceReference<Nucleotide>::create("ACGT")};
      builder.addText("ACTT");
      builder.addText("ACTT");
      builder.addText("ACGT");
      return builder;
   };
   const auto known = SequenceReference<Nucleotide>::create("ACTT");
   const auto other = SequenceReference<Nucleotide>::create("AAAA");
   const auto chunk = make_builder().finishWithLocalReference(
      std::vector<std::shared_ptr<const SequenceReference<Nucleotide>>>{other, known}
   );
   EXPECT_EQ(chunk.sharedReference(), known);
   EXPECT_EQ(reconstructAll(chunk), (std::vector<std::string>{"ACTT", "ACTT", "ACGT"}));

   const auto unknown = make_builder().finishWithLocalReference({});
   EXPECT_EQ(unknown.reference().text(), "ACTT");
   EXPECT_NE(unknown.sharedReference(), known);

   // A chunk that keeps the reference keeps the builder's reference object
   const auto reference = SequenceReference<Nucleotide>::create("ACGT");
   SequenceChunkBuilder<Nucleotide> builder{reference};
   builder.addText("ACGT");
   builder.addNullRow();
   EXPECT_EQ(std::move(builder).finishWithLocalReference({}).sharedReference(), reference);
}

}  // namespace rhydb::storage::sequence
