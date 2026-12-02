#include "rhydb/storage/sequence/vertical_sequence_index.h"

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <memory>
#include <span>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

using rhydb::common::Buffer;
using rhydb::common::BufferBuilder;
using rhydb::roaring_util::ContainerType;
using rhydb::roaring_util::RoaringContainerView;
using rhydb::storage::sequence::VerticalSequenceIndex;
using rhydb::storage::sequence::VerticalSequenceIndexBuilder;
using rhydb::storage::sequence::VerticalSequenceIndexEntry;
using rhydb::storage::sequence::VerticalSequenceIndexHeader;
using ::testing::ElementsAre;
using ::testing::ElementsAreArray;
using ::testing::HasSubstr;
using ::testing::ThrowsMessage;

namespace {

std::vector<uint16_t> valuesOf(RoaringContainerView view) {
   return {view.begin(), RoaringContainerView::end()};
}

std::vector<uint16_t> range(uint16_t begin, uint16_t end, uint16_t step = 1) {
   std::vector<uint16_t> result;
   for (uint32_t value = begin; value < end; value += step) {
      result.push_back(static_cast<uint16_t>(value));
   }
   return result;
}

// The blob of an index with an array container at (1, 2) and (1, 5), a bitset container at (3, 0)
// and a run container at (7, 1).
Buffer exampleBuffer() {
   VerticalSequenceIndexBuilder builder;
   const std::vector<uint16_t> array_rows{3, 9, 27};
   const std::vector<uint16_t> other_array_rows{4};
   const auto bitset_rows = range(0, 20000, 3);
   const auto run_rows = range(100, 5000);
   builder.add(1, 2, array_rows);
   builder.add(1, 5, other_array_rows);
   builder.add(3, 0, bitset_rows);
   builder.add(7, 1, run_rows);
   return std::move(builder).finish();
}

// A copy of `buffer` in freshly allocated memory, as it would be after reading it back from disk,
// with `corrupt` applied to its bytes.
Buffer copyOf(
   const Buffer& buffer,
   const std::function<void(std::span<std::byte>)>& corrupt = [](auto /*bytes*/) {}
) {
   BufferBuilder builder{buffer.size()};
   builder.write(0, buffer.bytes());
   corrupt(builder.bytes());
   return std::move(builder).finish();
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
void expectExampleContent(const VerticalSequenceIndex& index) {
   ASSERT_EQ(index.entries().size(), 4);

   const auto at_one = index.entriesAtPosition(1);
   ASSERT_EQ(at_one.size(), 2);
   EXPECT_EQ(
      std::pair(at_one[0].symbol, at_one[0].type), std::pair(uint8_t{2}, ContainerType::ARRAY)
   );
   EXPECT_THAT(valuesOf(index.container(at_one[0])), ElementsAre(3, 9, 27));
   EXPECT_EQ(at_one[1].symbol, 5);
   EXPECT_THAT(valuesOf(index.container(at_one[1])), ElementsAre(4));

   for (const auto& [position, type, rows] : {
           std::tuple{3U, ContainerType::BITSET, range(0, 20000, 3)},
           std::tuple{7U, ContainerType::RUN, range(100, 5000)},
        }) {
      const auto entries = index.entriesAtPosition(position);
      ASSERT_EQ(entries.size(), 1);
      EXPECT_EQ(entries[0].type, type);
      EXPECT_EQ(index.container(entries[0]).getCardinality(), rows.size());
      EXPECT_THAT(valuesOf(index.container(entries[0])), ElementsAreArray(rows));
   }
   for (const uint32_t position : {0, 2, 8}) {
      EXPECT_TRUE(index.entriesAtPosition(position).empty());
   }
}

VerticalSequenceIndexEntry* entryOf(std::span<std::byte> bytes, size_t index) {
   return reinterpret_cast<VerticalSequenceIndexEntry*>(  // NOLINT(*-reinterpret-cast)
      bytes.data() + sizeof(VerticalSequenceIndexHeader) + (index * sizeof(VerticalSequenceIndexEntry))
   );
}

/// The payload bytes of the `index`-th entry.
std::span<std::byte> payloadOf(std::span<std::byte> bytes, size_t index) {
   VerticalSequenceIndexHeader header;
   std::memcpy(&header, bytes.data(), sizeof(header));
   const auto* entry = entryOf(bytes, index);
   return bytes.subspan(header.payload_offset + entry->payload_offset, entry->payload_size);
}

/// Writes `values` of type `T` over the start of `bytes`.
template <typename T>
void writeValues(std::span<std::byte> bytes, const std::vector<T>& values) {
   std::memcpy(bytes.data(), values.data(), values.size() * sizeof(T));
}

}  // namespace

TEST(VerticalSequenceIndex, emptyIndexIsRereadable) {
   VerticalSequenceIndexBuilder builder;
   builder.add(0, 0, std::span<const uint16_t>{});  // An empty container is skipped
   const auto buffer = std::move(builder).finish();
   const auto index = VerticalSequenceIndex::fromBuffer(buffer);
   EXPECT_TRUE(index.entries().empty());
   EXPECT_TRUE(index.entriesAtPosition(0).empty());
   EXPECT_EQ(index.payloadSizeInBytes(), 0);
   const auto copy = copyOf(buffer);
   EXPECT_TRUE(VerticalSequenceIndex::fromBuffer(copy).entries().empty());
}

TEST(VerticalSequenceIndex, storesEveryContainerTypeAndRereadsItInPlace) {
   const auto buffer = exampleBuffer();
   expectExampleContent(VerticalSequenceIndex::fromBuffer(buffer));

   const auto copy = copyOf(buffer);
   const auto index = VerticalSequenceIndex::fromBuffer(copy);
   expectExampleContent(index);
   // The containers are views into the new bytes.
   const auto* payload = index.container(index.entriesAtPosition(3)[0]).payload().data();
   EXPECT_GE(payload, copy.bytes().data());
   EXPECT_LT(payload, copy.bytes().data() + copy.size());
   EXPECT_EQ(reinterpret_cast<uintptr_t>(payload) % VerticalSequenceIndex::ALIGNMENT, 0);  // NOLINT
}

TEST(VerticalSequenceIndex, rejectsMalformedBytes) {
   using Corrupt = std::function<void(std::span<std::byte>)>;
   const std::vector<std::pair<Corrupt, std::string>> cases{
      {[](auto bytes) { bytes[0] = std::byte{0}; }, "magic"},
      {
         [](auto bytes) {
            VerticalSequenceIndexHeader header;
            std::memcpy(&header, bytes.data(), sizeof(header));
            header.num_entries = 1'000'000;
            std::memcpy(bytes.data(), &header, sizeof(header));
         },
         "do not fit",
      },
      {[](auto bytes) { entryOf(bytes, 2)->payload_offset += 8; }, "outside the payload section"},
      {[](auto bytes) { entryOf(bytes, 0)->payload_offset += 1; }, "misaligned payload"},
      {[](auto bytes) { entryOf(bytes, 0)->cardinality = 5; }, "does not match its type"},
      {[](auto bytes) { entryOf(bytes, 1)->type = static_cast<ContainerType>(9); }, "unknown"},
      {[](auto bytes) { entryOf(bytes, 1)->symbol = 1; }, "not strictly sorted"},
      // Well-sized payloads whose content does not match: see `fromUntrustedPayload`'s test for
      // the other cases
      {[](auto bytes) { entryOf(bytes, 2)->cardinality -= 1; }, "set bits"},
      {
         [](auto bytes) { writeValues<uint16_t>(payloadOf(bytes, 0), {9, 3, 27}); },
         "not strictly ascending",
      },
      {
         [](auto bytes) { writeValues<uint16_t>(payloadOf(bytes, 3), {65000, 4899}); },
         "beyond 2^16",
      },
   };
   const auto buffer = exampleBuffer();
   for (const auto& [corrupt, message] : cases) {
      const auto copy = copyOf(buffer, corrupt);
      EXPECT_THAT(
         [&]() { static_cast<void>(VerticalSequenceIndex::fromBuffer(copy)); },
         ThrowsMessage<std::runtime_error>(HasSubstr(message))
      );
   }
   const auto truncated = BufferBuilder{10}.finish();
   EXPECT_THAT(
      [&]() { static_cast<void>(VerticalSequenceIndex::fromBuffer(truncated)); },
      ThrowsMessage<std::runtime_error>(HasSubstr("cannot hold a header"))
   );
}

TEST(VerticalSequenceIndex, findsTheEntriesOfEveryPositionOfAnUnevenlyFilledIndex) {
   // Positions with one, several or no entries, crowded at the start and sparse at the end
   VerticalSequenceIndexBuilder builder;
   std::vector<std::vector<uint8_t>> symbols_at(1000);
   for (uint32_t position = 0; position < 1000; ++position) {
      uint8_t num_symbols = 0;
      if (position < 100) {
         num_symbols = position % 7;
      } else if (position % 97 == 0) {
         num_symbols = 2;
      }
      for (uint8_t symbol = 0; symbol < num_symbols; ++symbol) {
         const std::vector<uint16_t> rows{static_cast<uint16_t>(position)};
         builder.add(position, symbol, rows);
         symbols_at[position].push_back(symbol);
      }
   }
   const auto buffer = std::move(builder).finish();
   const auto index = VerticalSequenceIndex::fromBuffer(buffer);
   for (uint32_t position = 0; position < 1100; ++position) {
      std::vector<uint8_t> found;
      for (const auto& entry : index.entriesAtPosition(position)) {
         EXPECT_EQ(entry.position, position);
         found.push_back(entry.symbol);
      }
      EXPECT_EQ(found, position < 1000 ? symbols_at[position] : std::vector<uint8_t>{})
         << "at position " << position;
   }
}

TEST(VerticalSequenceIndex, rejectsRunContainersWithMoreThanTwoToTheFifteenRuns) {
   // 17 bitset payloads leave room for a payload of 2^15 + 1 runs
   VerticalSequenceIndexBuilder builder;
   const auto bitset_rows = range(0, 20000, 3);
   for (uint32_t position = 0; position < 17; ++position) {
      builder.add(position, 0, bitset_rows);
   }
   const auto buffer = std::move(builder).finish();
   // The first entry turned into the runs {0}, {2}, {4}, ... (as many as fit into 2^16 values
   // without touching each other) over the payloads of the others, which are dropped
   const auto with_runs = [&](uint32_t num_runs) {
      return copyOf(buffer, [&](auto bytes) {
         VerticalSequenceIndexHeader header;
         std::memcpy(&header, bytes.data(), sizeof(header));
         header.num_entries = 1;
         std::memcpy(bytes.data(), &header, sizeof(header));
         auto* entry = entryOf(bytes, 0);
         entry->type = ContainerType::RUN;
         entry->cardinality = num_runs;
         entry->payload_size = num_runs * 4;
         std::vector<uint16_t> runs;
         for (uint32_t run = 0; run < num_runs; ++run) {
            runs.push_back(static_cast<uint16_t>(2 * run));
            runs.push_back(0);
         }
         writeValues(payloadOf(bytes, 0), runs);
      });
   };
   const auto most_runs = with_runs(1U << 15);
   EXPECT_NO_THROW(static_cast<void>(VerticalSequenceIndex::fromBuffer(most_runs)));
   const auto too_many_runs = with_runs((1U << 15) + 1);
   EXPECT_THAT(
      [&]() { static_cast<void>(VerticalSequenceIndex::fromBuffer(too_many_runs)); },
      ThrowsMessage<std::runtime_error>(HasSubstr("32769 runs"))
   );
}
