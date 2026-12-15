#include "rhydb/query_engine/filter/operators/selection.h"

#include <gtest/gtest.h>
#include <roaring/roaring.hh>

#include "rhydb/common/aligned_sequence.h"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/bitmap_producer.h"
#include "rhydb/query_engine/filter/operators/row_set_plan_operators.h"
#include "rhydb/storage/column/int_column.h"
#include "rhydb/storage/sequence/sequence_chunk.h"

using rhydb::Bitmap;
using rhydb::Nucleotide;
using rhydb::query_engine::filter::operators::BitmapProducer;
using rhydb::query_engine::filter::operators::Comparator;
using rhydb::query_engine::filter::operators::CompareToValueSelection;
using rhydb::query_engine::filter::operators::Operator;
using rhydb::query_engine::filter::operators::Predicate;
using RowSetLeafPredicate = rhydb::query_engine::filter::operators::RowSetLeafPredicate<Nucleotide>;
using rhydb::query_engine::filter::operators::Selection;
using rhydb::storage::column::ColumnMetadata;
using rhydb::storage::column::Int32Column;
using rhydb::storage::column::RowLayout;
using ChunkGroup = rhydb::storage::sequence::ChunkGroup<Nucleotide>;
using RowSetLeaf = rhydb::storage::sequence::RowSetLeaf<Nucleotide>;
using SequenceChunk = rhydb::storage::sequence::SequenceChunk<Nucleotide>;
using SequenceChunkBuilder = rhydb::storage::sequence::SequenceChunkBuilder<Nucleotide>;
using SequenceReference = rhydb::storage::sequence::SequenceReference<Nucleotide>;

namespace {

std::pair<std::shared_ptr<ColumnMetadata>, Int32Column> makeTestColumn(
   const std::vector<int32_t>& values
) {
   auto metadata = std::make_shared<ColumnMetadata>("test");
   Int32Column test_column{metadata.get()};
   Int32Column::Builder builder;
   for (auto value : values) {
      builder.insert(value);
   }
   RHYDB_ASSERT(test_column.appendChunk(builder.finalize()).has_value());
   return {metadata, std::move(test_column)};
}

}  // namespace

TEST(OperatorSelection, equalsShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::EQUALS, 1),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({1, 5, 6, 7, 8, 9}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({0, 2, 3, 4}));
}

TEST(OperatorSelection, notEqualsShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(
         test_column, Comparator::NOT_EQUALS, 1
      ),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 2, 3, 4}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({1, 5, 6, 7, 8, 9}));
}

TEST(OperatorSelection, lessShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::LESS, 1),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({1, 2, 3, 4, 5, 6, 7, 8, 9}));
}

TEST(OperatorSelection, lessOrEqualsShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(
         test_column, Comparator::LESS_OR_EQUALS, 1
      ),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({0, 1, 5, 6, 7, 8, 9}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({2, 3, 4}));
}

TEST(OperatorSelection, higherOrEqualsShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(
         test_column, Comparator::HIGHER_OR_EQUALS, 1
      ),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({1, 2, 3, 4, 5, 6, 7, 8, 9}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({0}));
}

TEST(OperatorSelection, higherShouldReturnCorrectValues) {
   const std::vector<int32_t> values({{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   auto under_test = std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::HIGHER, 1),
      row_layout
   );

   ASSERT_EQ(under_test->evaluate().toRoaring(), roaring::Roaring({2, 3, 4}));
   auto negated = Selection::negate(std::move(under_test));
   ASSERT_EQ(negated->evaluate().toRoaring(), roaring::Roaring({0, 1, 5, 6, 7, 8, 9}));
}

TEST(OperatorSelection, correctWithNegativeNumbers) {
   const std::vector<int32_t> values({{0, -1, 4, 4, 4, -1, -1, -1, -1, -1}});
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   const Selection under_test(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::EQUALS, -1),
      row_layout
   );

   ASSERT_EQ(under_test.evaluate().toRoaring(), roaring::Roaring({1, 5, 6, 7, 8, 9}));
}

TEST(OperatorSelection, returnsCorrectTypeInfo) {
   const std::vector<int32_t> values{{0, 1, 4, 4, 4, 1, 1, 1, 1, 1}};
   auto [metadata, test_column] = makeTestColumn(values);
   const auto row_layout = RowLayout::of(values.size());

   const Selection under_test(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::EQUALS, -1),
      row_layout
   );

   ASSERT_EQ(under_test.type(), rhydb::query_engine::filter::operators::SELECTION);
}

namespace {

// A column of 100 rows holding value == row index, so global row ids map directly to bitmap bits.
std::pair<std::shared_ptr<ColumnMetadata>, Int32Column> makeRangeTestColumn() {
   std::vector<int32_t> values;
   values.reserve(100);
   for (int32_t i = 0; i < 100; ++i) {
      values.push_back(i);
   }
   return makeTestColumn(values);
}

// value >= 10 AND value < 50, as two separate predicates, matching rows [10, 50).
std::vector<std::unique_ptr<Predicate>> makeRangePredicates(const Int32Column& column) {
   std::vector<std::unique_ptr<Predicate>> predicates;
   predicates.push_back(
      std::make_unique<CompareToValueSelection<Int32Column>>(
         column, Comparator::HIGHER_OR_EQUALS, 10
      )
   );
   predicates.push_back(
      std::make_unique<CompareToValueSelection<Int32Column>>(column, Comparator::LESS, 50)
   );
   return predicates;
}

roaring::Roaring rangeBitmap(uint32_t start, uint32_t end) {
   roaring::Roaring result;
   result.addRange(start, end);
   return result;
}

}  // namespace

TEST(OperatorSelection, multiplePredicatesWithoutChildReturnCorrectValues) {
   auto [metadata, test_column] = makeRangeTestColumn();
   const auto row_layout = RowLayout::of(100);

   const Selection under_test(makeRangePredicates(test_column), row_layout);

   ASSERT_EQ(under_test.evaluate().toRoaring(), rangeBitmap(10, 50));
}

TEST(OperatorSelection, multiplePredicatesWithLargeChildReturnCorrectValues) {
   auto [metadata, test_column] = makeRangeTestColumn();
   const auto row_layout = RowLayout::of(100);

   // Child cardinality (75) exceeds numRows / 10 == 10, but CompareToValueSelection does not
   // evaluate chunks in bulk, so every child row is still matched against all predicates.
   const roaring::Roaring child_bitmap = rangeBitmap(5, 80);
   std::unique_ptr<Operator> child =
      std::make_unique<BitmapProducer>([&] { return Bitmap(&child_bitmap); }, row_layout);

   const Selection under_test(std::move(child), makeRangePredicates(test_column), row_layout);

   // child [5, 80) intersected with [10, 50) == [10, 50).
   ASSERT_EQ(under_test.evaluate().toRoaring(), rangeBitmap(10, 50));
}

TEST(OperatorSelection, multiplePredicatesWithSmallChildReturnCorrectValues) {
   auto [metadata, test_column] = makeRangeTestColumn();
   const auto row_layout = RowLayout::of(100);

   // Child cardinality (5) is <= numRows / 10 == 10, so the small-child branch matches every child
   // row against all predicates. Rows 5 and 60 and 99 fail the [10, 50) range.
   const roaring::Roaring child_bitmap({5, 15, 45, 60, 99});
   std::unique_ptr<Operator> child =
      std::make_unique<BitmapProducer>([&] { return Bitmap(&child_bitmap); }, row_layout);

   const Selection under_test(std::move(child), makeRangePredicates(test_column), row_layout);

   ASSERT_EQ(under_test.evaluate().toRoaring(), roaring::Roaring({15, 45}));
}

TEST(OperatorSelection, bulkPredicateWithLargeChildReturnsCorrectValues) {
   auto [metadata, test_column] = makeRangeTestColumn();
   const auto row_layout = RowLayout::of(100);

   // Position 2 is covered exactly in the even rows.
   SequenceChunkBuilder chunk_builder{SequenceReference::create("AAAAA")};
   for (uint32_t row = 0; row < 100; ++row) {
      std::vector<uint32_t> missing_positions;
      if (row % 2 == 1) {
         missing_positions.push_back(2);
      }
      chunk_builder.addRow(
         rhydb::Coverage{.start = 0, .end = 5, .missing_positions = missing_positions}, {}
      );
   }
   const RowSetLeaf covered_rows{
      .kind = RowSetLeaf::Kind::COVERED_ROWS,
      .chunks =
         std::make_shared<const ChunkGroup>(std::vector<std::shared_ptr<const SequenceChunk>>{
            std::make_shared<const SequenceChunk>(std::move(chunk_builder).finish()),
         }),
      .position = 2,
      .symbols = {},
   };

   std::vector<std::unique_ptr<Predicate>> predicates;
   predicates.push_back(
      std::make_unique<CompareToValueSelection<Int32Column>>(test_column, Comparator::LESS, 50)
   );
   predicates.push_back(std::make_unique<RowSetLeafPredicate>(covered_rows));

   // The covered rows predicate evaluates chunks in bulk, so with a child this large Selection may
   // intersect the child with the predicate's whole chunk.
   const roaring::Roaring child_bitmap = rangeBitmap(5, 80);
   std::unique_ptr<Operator> child =
      std::make_unique<BitmapProducer>([&] { return Bitmap(&child_bitmap); }, row_layout);

   const Selection under_test(std::move(child), std::move(predicates), row_layout);

   // Even rows of child [5, 80) intersected with [0, 50).
   roaring::Roaring expected;
   for (uint32_t row = 6; row < 50; row += 2) {
      expected.add(row);
   }
   ASSERT_EQ(under_test.evaluate().toRoaring(), expected);
}
