#include "rhydb/storage/sequence/row_set_plan.h"

#include <memory>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

namespace rhydb::storage::sequence {
namespace {

using Chunk = SequenceChunk<Nucleotide>;

/// A chunk over `reference` holding one row of it, and a null row if `with_null_row`
std::shared_ptr<const Chunk> chunkOver(const std::string& reference, bool with_null_row) {
   SequenceChunkBuilder<Nucleotide> builder{SequenceReference<Nucleotide>::create(reference)};
   builder.addText(reference);
   if (with_null_row) {
      builder.addNullRow();
   }
   return std::make_shared<const Chunk>(std::move(builder).finish());
}

SymbolSet<Nucleotide> symbolsOf(const std::string& symbol_chars) {
   SymbolSet<Nucleotide> symbols;
   for (const char symbol : symbol_chars) {
      symbols.add(Nucleotide::charToSymbol(symbol).value());
   }
   return symbols;
}

struct PlanShapeCase {
   std::string symbols;
   bool with_null_rows;
   std::string expected_plan;
};

}  // namespace

// Planned at position 0 of a chunk over A with a null row and a chunk over T without
TEST(PlanSymbolsAt, choosesThePlanByWhetherTheReferenceAndTheMissingSymbolAreInTheSet) {
   const std::vector<std::shared_ptr<const Chunk>> chunks{
      chunkOver("AC", /*with_null_row=*/true),
      chunkOver("TC", /*with_null_row=*/false),
   };
   const std::vector<PlanShapeCase> cases{
      // Neither reference symbol nor the missing symbol
      {
         .symbols = "C",
         .with_null_rows = false,
         .expected_plan = "StoredRowsWith(0, {C}) on all chunks",
      },
      {
         .symbols = "C",
         .with_null_rows = true,
         .expected_plan = "Union(StoredRowsWith(0, {C}) on all chunks, NullRows on all chunks)",
      },
      // The missing symbol
      {
         .symbols = "CN",
         .with_null_rows = false,
         .expected_plan =
            "Difference(Union(Difference(AllRows on all chunks, CoveredRows(0) on all chunks), "
            "StoredRowsWith(0, {CN}) on all chunks), NullRows on all chunks)",
      },
      {
         .symbols = "CN",
         .with_null_rows = true,
         .expected_plan = "Union(Difference(AllRows on all chunks, CoveredRows(0) on all chunks), "
                          "StoredRowsWith(0, {CN}) on all chunks)",
      },
      // Both reference symbols
      {
         .symbols = "AT",
         .with_null_rows = false,
         .expected_plan =
            "Difference(CoveredRows(0) on all chunks, StoredRowsWith(0, {-CGRYSWKMBDHVN}) on all "
            "chunks)",
      },
      // Both reference symbols and the missing symbol
      {
         .symbols = "ATN",
         .with_null_rows = true,
         .expected_plan =
            "Difference(AllRows on all chunks, StoredRowsWith(0, {-CGRYSWKMBDHV}) on all chunks)",
      },
      // The reference symbol of the first chunk only: one plan per group, and the null rows only
      // in the group that has some
      {
         .symbols = "A",
         .with_null_rows = true,
         .expected_plan =
            "Union(StoredRowsWith(0, {A}) on chunks {1}, Union(Difference(CoveredRows(0) on chunks "
            "{0}, "
            "StoredRowsWith(0, {-CGTRYSWKMBDHVN}) on chunks {0}), NullRows on chunks {0}))",
      },
   };
   for (const auto& [symbols, with_null_rows, expected_plan] : cases) {
      EXPECT_EQ(
         planSymbolsAt<Nucleotide>(chunks, 0, symbolsOf(symbols), with_null_rows).toString(),
         expected_plan
      ) << "symbols {"
        << symbols << "} with null rows " << with_null_rows;
   }
}

TEST(PlanSymbolsAt, ofNoChunksIsTheEmptyUnion) {
   EXPECT_EQ(planSymbolsAt<Nucleotide>({}, 0, symbolsOf("A"), false).toString(), "Union()");
}

}  // namespace rhydb::storage::sequence
