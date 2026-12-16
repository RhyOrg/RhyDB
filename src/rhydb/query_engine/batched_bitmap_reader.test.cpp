#include "rhydb/query_engine/batched_bitmap_reader.h"

#include <gtest/gtest.h>

#include <memory>
#include <set>
#include <stdexcept>
#include <string>

#include <roaring/roaring.hh>

#include "rhydb/common/bitmap.h"
#include "rhydb/query_engine/filter/operators/selection.h"

using rhydb::query_engine::BatchedBitmapReader;

TEST(BatchedBitmapReader, batchesCorrectly) {
   roaring::Roaring bitmap{0, 1, 2, 3, 4};
   BatchedBitmapReader under_test{bitmap, 1};
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{0, 1}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{2, 3}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{4}));
   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}

TEST(BatchedBitmapReader, batchesCorrectlySingletons) {
   roaring::Roaring bitmap{0, 1, 3, 4};
   BatchedBitmapReader under_test{bitmap, 0};
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{0}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{1}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{3}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{4}));
   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}

TEST(BatchedBitmapReader, batchesCorrectlyEmpty) {
   roaring::Roaring bitmap{};
   BatchedBitmapReader under_test{bitmap, 22};
   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}

TEST(BatchedBitmapReader, batchesCorrectlyLargeValues) {
   uint32_t offset = 1 << 20;
   roaring::Roaring bitmap{
      offset + 1,
      offset + 3,
      offset + 5,
      offset + 7,
      offset + 9,
      offset + 11,
      offset + 13,
   };
   BatchedBitmapReader under_test{bitmap, 2};
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{offset + 1, offset + 3, offset + 5}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{offset + 7, offset + 9, offset + 11}));
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{offset + 13}));
   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}

TEST(BatchedBitmapReader, batchesCorrectlyHundredsOfValues) {
   const size_t batch_size = 75;

   roaring::Roaring initial_bitmap;
   for (uint32_t i = 0; i < 500; ++i) {
      initial_bitmap.add(i);
   }
   initial_bitmap.add(1000);
   initial_bitmap.add(1002);
   initial_bitmap.add(1004);

   BatchedBitmapReader under_test{initial_bitmap, batch_size - 1};

   size_t expected_batches = (initial_bitmap.cardinality() + batch_size - 1) / batch_size;
   size_t current_value_idx = 0;

   for (size_t i = 0; i < expected_batches; ++i) {
      std::optional<roaring::Roaring> actual_batch = under_test.nextBatch();
      ASSERT_TRUE(actual_batch.has_value());

      roaring::Roaring expected_batch;
      for (uint32_t j = 0; j < batch_size && current_value_idx < initial_bitmap.cardinality();
           ++j) {
         uint32_t val;
         initial_bitmap.select(current_value_idx, &val);
         expected_batch.add(val);
         current_value_idx++;
      }

      ASSERT_EQ(*actual_batch, expected_batch);
   }

   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}

namespace {

/// Matches a fixed set of rows, like a filter on a string column without an index (`strain` in a
/// list of accessions): it relies on the default `Predicate::makeChunk`.
class MatchRows : public rhydb::query_engine::filter::operators::Predicate {
  public:
   explicit MatchRows(std::set<uint32_t> rows)
       : rows(std::move(rows)) {}

   [[nodiscard]] std::string toString() const override { return "MatchRows"; }
   [[nodiscard]] bool match(rhydb::storage::column::RowId row_id) const override {
      return rows.contains(row_id.toGlobal());
   }
   [[nodiscard]] std::unique_ptr<Predicate> copy() const override {
      return std::make_unique<MatchRows>(rows);
   }
   [[nodiscard]] std::unique_ptr<Predicate> negate() const override {
      throw std::logic_error("not needed");
   }

  private:
   std::set<uint32_t> rows;
};

}  // namespace

// Regression test for https://github.com/RhyOrg/RhyDB/issues/1904 (via #1869): a sparse filter
// result on a full 2^16-row chunk is built as a bitset container holding only a few rows. When
// the batch range starts within the last 4,096 rows of that chunk and crosses into the next one,
// intersecting the range (a run container of <= 4,096 rows) with the sparse bitset makes CRoaring
// write one element past the end of the array it allocates. ASan reports a heap-buffer-overflow;
// release builds corrupt the heap and crash later.
TEST(BatchedBitmapReader, sparseFilterResultCrossingAChunkBoundary) {
   const uint32_t chunk_size = 1U << 16U;
   const std::set<uint32_t> matching_rows{61500, 61600, chunk_size + 10};
   const MatchRows predicate{matching_rows};

   const auto filter_result = rhydb::Bitmap::fromChunks(2, [&](size_t chunk_id) {
      return predicate.makeChunk(static_cast<uint16_t>(chunk_id), chunk_size);
   });

   BatchedBitmapReader under_test{filter_result.toRoaring(), 1000};
   ASSERT_EQ(under_test.nextBatch(), (roaring::Roaring{61500, 61600, chunk_size + 10}));
   ASSERT_EQ(under_test.nextBatch(), std::nullopt);
}
