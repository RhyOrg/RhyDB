#include "rhydb/query_engine/filter/operators/range_selection.h"

#include <gtest/gtest.h>
#include <roaring/roaring.hh>

using rhydb::query_engine::filter::operators::RangeSelection;
using rhydb::storage::column::RowId;
using rhydb::storage::column::RowLayout;

TEST(OperatorRangeSelection, evaluateShouldReturnCorrectValues) {
   const auto row_layout = RowLayout::of(8);
   std::vector<RangeSelection::Range> test_ranges(
      // NOLINTNEXTLINE(readability-magic-numbers)
      {
         {
            RangeSelection::Range{RowId::fromGlobal(0), RowId::fromGlobal(2)},
            RangeSelection::Range{RowId::fromGlobal(3), RowId::fromGlobal(5)},
         },
      }
   );

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 1, 3, 4}));
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({2, 5, 6, 7}));
}

TEST(OperatorRangeSelection, evaluateShouldReturnCorrectValuesEmptyDatabase) {
   std::vector<RangeSelection::Range> test_ranges;
   const auto row_layout = RowLayout::of();

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring());
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring());
}

TEST(OperatorRangeSelection, evaluateShouldReturnCorrectValuesEmptyRanges) {
   std::vector<RangeSelection::Range> test_ranges({
      {
         RangeSelection::Range{RowId::fromGlobal(0), RowId::fromGlobal(0)},
         RangeSelection::Range{RowId::fromGlobal(4), RowId::fromGlobal(4)},
      },
   });
   const auto row_layout = RowLayout::of(9);

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring());
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({0, 1, 2, 3, 4, 5, 6, 7, 8}));
}

TEST(OperatorRangeSelection, evaluateShouldReturnCorrectValuesFullRange) {
   const auto row_layout = RowLayout::of(8);
   // NOLINTNEXTLINE(readability-magic-numbers)
   std::vector<RangeSelection::Range> test_ranges({
      {
         RangeSelection::Range{
            RowId::fromGlobal(0),
            RowId{.chunk_id = static_cast<uint16_t>(row_layout.numChunks()), .row_in_chunk = 0},
         },
      },
   });

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 1, 2, 3, 4, 5, 6, 7}));
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring());
}

TEST(OperatorRangeSelection, evaluateShouldReturnCorrectValuesMeetingRanges) {
   std::vector<RangeSelection::Range> test_ranges({
      {
         RangeSelection::Range{RowId::fromGlobal(0), RowId::fromGlobal(2)},
         RangeSelection::Range{RowId::fromGlobal(2), RowId::fromGlobal(4)},
      },
   });
   const auto row_layout = RowLayout::of(9);

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 1, 2, 3}));
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({4, 5, 6, 7, 8}));
}

TEST(OperatorRangeSelection, evaluateExpandsRangeSpanningMultipleChunks) {
   // Three chunks laid out at the 2^16-aligned global offsets 0, 65536 and 131072. A single range
   // from chunk 0 to chunk 2 forces the cross-chunk branch: a partial first chunk, a fully covered
   // middle chunk and a partial last chunk.
   const auto row_layout = RowLayout::of(4, 3, 5);
   std::vector<RangeSelection::Range> test_ranges({
      {
         RangeSelection::Range{
            RowId{.chunk_id = 0, .row_in_chunk = 2},
            RowId{.chunk_id = 2, .row_in_chunk = 2},
         },
      },
   });

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);

   const roaring::Roaring expected({
      RowId{.chunk_id = 0, .row_in_chunk = 2}.toGlobal(),  // partial first chunk
      RowId{.chunk_id = 0, .row_in_chunk = 3}.toGlobal(),
      RowId{.chunk_id = 1, .row_in_chunk = 0}.toGlobal(),  // full middle chunk
      RowId{.chunk_id = 1, .row_in_chunk = 1}.toGlobal(),
      RowId{.chunk_id = 1, .row_in_chunk = 2}.toGlobal(),
      RowId{.chunk_id = 2, .row_in_chunk = 0}.toGlobal(),  // partial last chunk
      RowId{.chunk_id = 2, .row_in_chunk = 1}.toGlobal(),
   });
   ASSERT_EQ(under_test->evaluate().toRoaring(), expected);

   // The complement covers every other valid row id, including the cross-chunk ranges at the edges.
   auto negated = RangeSelection::negate(std::move(under_test));
   const roaring::Roaring expected_negated({
      RowId{.chunk_id = 0, .row_in_chunk = 0}.toGlobal(),
      RowId{.chunk_id = 0, .row_in_chunk = 1}.toGlobal(),
      RowId{.chunk_id = 2, .row_in_chunk = 2}.toGlobal(),
      RowId{.chunk_id = 2, .row_in_chunk = 3}.toGlobal(),
      RowId{.chunk_id = 2, .row_in_chunk = 4}.toGlobal(),
   });
   ASSERT_EQ(negated->evaluate().toRoaring(), expected_negated);
}

namespace {

RowId rowId(uint16_t chunk_id, uint16_t row_in_chunk) {
   return RowId{.chunk_id = chunk_id, .row_in_chunk = row_in_chunk};
}

uint32_t global(uint16_t chunk_id, uint16_t row_in_chunk) {
   return rowId(chunk_id, row_in_chunk).toGlobal();
}

}  // namespace

TEST(OperatorRangeSelection, unsortedRangesSelectTheSameRowsAsSortedRanges) {
   const auto row_layout = RowLayout::of(10);
   std::vector<RangeSelection::Range> sorted_ranges;
   sorted_ranges.emplace_back(RowId::fromGlobal(0), RowId::fromGlobal(2));
   sorted_ranges.emplace_back(RowId::fromGlobal(3), RowId::fromGlobal(4));
   sorted_ranges.emplace_back(RowId::fromGlobal(5), RowId::fromGlobal(7));
   std::vector<RangeSelection::Range> unsorted_ranges;
   unsorted_ranges.emplace_back(RowId::fromGlobal(5), RowId::fromGlobal(7));
   unsorted_ranges.emplace_back(RowId::fromGlobal(0), RowId::fromGlobal(2));
   unsorted_ranges.emplace_back(RowId::fromGlobal(3), RowId::fromGlobal(4));

   const RangeSelection sorted(std::move(sorted_ranges), row_layout);
   auto unsorted = std::make_unique<RangeSelection>(std::move(unsorted_ranges), row_layout);

   ASSERT_EQ(unsorted->evaluate().toRoaring(), roaring::Roaring({0, 1, 3, 5, 6}));
   ASSERT_EQ(unsorted->toString(), sorted.toString());
   auto negated = RangeSelection::negate(std::move(unsorted));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({2, 4, 7, 8, 9}));
}

TEST(OperatorRangeSelection, overlappingAndTouchingRangesAreMerged) {
   const auto row_layout = RowLayout::of(10);
   std::vector<RangeSelection::Range> test_ranges;
   test_ranges.emplace_back(RowId::fromGlobal(2), RowId::fromGlobal(6));
   test_ranges.emplace_back(RowId::fromGlobal(0), RowId::fromGlobal(4));
   test_ranges.emplace_back(RowId::fromGlobal(6), RowId::fromGlobal(8));
   test_ranges.emplace_back(RowId::fromGlobal(1), RowId::fromGlobal(2));

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);

   ASSERT_EQ(under_test->toString(), "RangeSelection((0,0)-(0,8))");
   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 1, 2, 3, 4, 5, 6, 7}));
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({8, 9}));
}

TEST(OperatorRangeSelection, invertedRangeSelectsNothing) {
   const auto row_layout = RowLayout::of(5);
   std::vector<RangeSelection::Range> test_ranges;
   test_ranges.emplace_back(rowId(0, 3), rowId(0, 1));

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring());
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({0, 1, 2, 3, 4}));
}

TEST(OperatorRangeSelection, oneRangePerChunkMergesIntoOneRange) {
   // The ranges of a sorted column whose matching rows are chunk 1 from row 2 to chunk 3 up to row
   // 2, one range per chunk and empty ones for the chunks without matches
   const auto row_layout = RowLayout::of(4, 4, 4, 4, 4);
   std::vector<RangeSelection::Range> test_ranges;
   test_ranges.emplace_back(rowId(1, 0), rowId(1, 0));
   test_ranges.emplace_back(rowId(1, 2), rowId(2, 0));
   test_ranges.emplace_back(rowId(2, 0), rowId(3, 0));
   test_ranges.emplace_back(rowId(3, 0), rowId(3, 2));
   test_ranges.emplace_back(rowId(4, 0), rowId(4, 0));

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);

   ASSERT_EQ(under_test->toString(), "RangeSelection((1,2)-(3,2))");
   const roaring::Roaring expected({
      global(1, 2),
      global(1, 3),
      global(2, 0),
      global(2, 1),
      global(2, 2),
      global(2, 3),
      global(3, 0),
      global(3, 1),
   });
   ASSERT_EQ(under_test->evaluate().toRoaring(), expected);
   auto negated = RangeSelection::negate(std::move(under_test));
   const roaring::Roaring expected_negated({
      global(0, 0),
      global(0, 1),
      global(0, 2),
      global(0, 3),
      global(1, 0),
      global(1, 1),
      global(3, 2),
      global(3, 3),
      global(4, 0),
      global(4, 1),
      global(4, 2),
      global(4, 3),
   });
   ASSERT_EQ(negated->evaluate().toRoaring(), expected_negated);
}

TEST(OperatorRangeSelection, evaluatesEachChunkAgainstOnlyItsOwnRanges) {
   // Chunk 0 lies before all ranges, chunk 1 holds one range, chunk 2 lies between ranges, chunk 3
   // holds two ranges, the last of which continues into chunk 4, and chunk 5 lies after all ranges.
   const auto row_layout = RowLayout::of(4, 4, 4, 4, 4, 4);
   std::vector<RangeSelection::Range> test_ranges;
   test_ranges.emplace_back(rowId(1, 1), rowId(1, 3));
   test_ranges.emplace_back(rowId(3, 0), rowId(3, 2));
   test_ranges.emplace_back(rowId(3, 3), rowId(4, 1));

   const RangeSelection under_test(std::move(test_ranges), row_layout);

   const roaring::Roaring expected({
      global(1, 1),
      global(1, 2),
      global(3, 0),
      global(3, 1),
      global(3, 3),
      global(4, 0),
   });
   ASSERT_EQ(under_test.evaluate().toRoaring(), expected);
}

TEST(OperatorRangeSelection, rangesEndingAndStartingAtChunkBoundaries) {
   // The first range ends where chunk 1 starts and the second starts where chunk 2 starts, so
   // neither selects any row of chunk 1
   const auto row_layout = RowLayout::of(4, 4, 4);
   std::vector<RangeSelection::Range> test_ranges;
   test_ranges.emplace_back(rowId(0, 2), rowId(1, 0));
   test_ranges.emplace_back(rowId(2, 0), rowId(3, 0));

   const RangeSelection under_test(std::move(test_ranges), row_layout);

   const roaring::Roaring expected({
      global(0, 2),
      global(0, 3),
      global(2, 0),
      global(2, 1),
      global(2, 2),
      global(2, 3),
   });
   ASSERT_EQ(under_test.evaluate().toRoaring(), expected);
}

TEST(OperatorRangeSelection, returnsCorrectTypeInfo) {
   std::vector<RangeSelection::Range> test_ranges({
      {
         RangeSelection::Range{RowId::fromGlobal(0), RowId::fromGlobal(2)},
         RangeSelection::Range{RowId::fromGlobal(2), RowId::fromGlobal(4)},
      },
   });
   const auto row_layout = RowLayout::of(8);

   auto under_test = std::make_unique<RangeSelection>(std::move(test_ranges), row_layout);

   ASSERT_EQ(under_test->type(), rhydb::query_engine::filter::operators::RANGE_SELECTION);
   auto negated = RangeSelection::negate(std::move(under_test));
   ASSERT_EQ(negated->type(), rhydb::query_engine::filter::operators::RANGE_SELECTION);
}
