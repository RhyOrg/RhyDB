#include "rhydb/roaring_util/roaring_container.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <iterator>
#include <span>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

#include <gtest/gtest.h>
#include <boost/archive/binary_iarchive.hpp>
#include <boost/archive/binary_oarchive.hpp>
#include <roaring/roaring.hh>

#include "rhydb/roaring_util/bitmap_builder.h"
#include "rhydb/roaring_util/container_access.h"
#include "rhydb/roaring_util/subset_ranks.h"

using rhydb::roaring_util::BitmapBuilderByContainer;
using rhydb::roaring_util::BITSET_CONTAINER_WORDS;
using rhydb::roaring_util::ContainerType;
using rhydb::roaring_util::CopyOnWriteContainer;
using rhydb::roaring_util::orIntoBitset;
using rhydb::roaring_util::RoaringContainer;
using rhydb::roaring_util::RoaringContainerView;
using rhydb::roaring_util::detail::ContainerAccess;

namespace {

// Reconstructs the set of low-16-bit values held by a container by materializing it into a
// single-container roaring bitmap.
roaring::Roaring toRoaring(const RoaringContainer& container) {
   BitmapBuilderByContainer builder;
   builder.addContainer(0, RoaringContainerView{container});
   return std::move(builder).getBitmap();
}

// The payload an owning container's views point at, to tell whether storage is shared.
const void* payloadOf(const RoaringContainer& container) {
   return RoaringContainerView{container}.payload().data();
}

// Collects the low-16-bit values yielded by iterating a view, in iteration order.
std::vector<uint16_t> iterate(const RoaringContainerView& view) {
   std::vector<uint16_t> values;
   for (const uint16_t value : view) {
      values.push_back(value);
   }
   return values;
}

// Builds an owning container holding exactly `values`. An empty list yields an empty container
// (cardinality 0), which the set-algebra tests use to exercise the empty-operand paths.
RoaringContainer makeContainer(std::initializer_list<uint16_t> values) {
   auto container =
      RoaringContainer::withCapacity(static_cast<int32_t>(std::max(values.size(), std::size_t{1})));
   for (const uint16_t value : values) {
      container.add(value);
   }
   return container;
}

}  // namespace

TEST(RoaringContainer, addAndCardinality) {
   auto container = RoaringContainer::withCapacity(4);
   EXPECT_TRUE(container.empty());

   container.add(3);
   container.add(7);
   container.add(9);

   EXPECT_EQ(container.getCardinality(), 3);
   EXPECT_FALSE(container.empty());
   EXPECT_EQ(toRoaring(container), (roaring::Roaring{3, 7, 9}));
}

TEST(RoaringContainer, addCheckedAndRemoveCheckedAreIdempotent) {
   // Starts with no allocated array at all, as the columns' per-chunk null containers do.
   auto container = RoaringContainer::withCapacity(0);
   EXPECT_FALSE(container.contains(4));

   EXPECT_TRUE(container.addChecked(4));
   EXPECT_FALSE(container.addChecked(4));
   EXPECT_TRUE(container.addChecked(2));
   EXPECT_EQ(container.getCardinality(), 2);
   EXPECT_TRUE(container.contains(4));

   EXPECT_TRUE(container.removeChecked(4));
   EXPECT_FALSE(container.removeChecked(4));
   EXPECT_EQ(container.getCardinality(), 1);
   EXPECT_FALSE(container.contains(4));
   EXPECT_EQ(toRoaring(container), (roaring::Roaring{2}));
}

TEST(RoaringContainer, removeCheckedShrinksBitsetBackToArray) {
   auto container = RoaringContainer::withCapacity(1);
   for (uint32_t value = 0; value <= 4096; ++value) {
      container.add(static_cast<uint16_t>(value));
   }
   EXPECT_EQ(container.getType(), ContainerType::BITSET);

   EXPECT_TRUE(container.removeChecked(0));
   EXPECT_EQ(container.getType(), ContainerType::ARRAY);
   EXPECT_EQ(container.getCardinality(), 4096);
   EXPECT_FALSE(container.contains(0));
   EXPECT_TRUE(container.contains(4096));
}

TEST(RoaringContainer, subtractAssignRemovesValues) {
   auto container = makeContainer({1, 2, 3, 5});
   const auto subtrahend = makeContainer({2, 5, 9});

   container -= RoaringContainerView{subtrahend};
   EXPECT_EQ(container.getCardinality(), 2);
   EXPECT_EQ(toRoaring(container), (roaring::Roaring{1, 3}));

   auto empty = makeContainer({});
   empty -= RoaringContainerView{subtrahend};
   EXPECT_TRUE(empty.empty());
}

TEST(RoaringContainer, growsFromArrayToBitset) {
   // A small capacity starts as an array container and must transparently grow past the array
   // container limit into a bitset as values are added.
   auto container = RoaringContainer::withCapacity(1);
   const uint16_t count = 20000;
   for (uint16_t value = 0; value < count; ++value) {
      container.add(value);
   }
   EXPECT_EQ(container.getCardinality(), count);
   roaring::Roaring expected;
   expected.addRange(0, count);
   EXPECT_EQ(toRoaring(container), expected);
}

namespace {

// Roaring assumes that a bitset container holds more values than an array container can. Checks
// that invariant, among roaring's others, for a container.
void expectValid(const RoaringContainer& container) {
   const char* reason = nullptr;
   EXPECT_TRUE(
      roaring::internal::container_internal_validate(
         ContainerAccess::raw(container), ContainerAccess::typecode(container), &reason
      )
   ) << reason;
}

}  // namespace

TEST(RoaringContainer, withCapacityBeyondArrayLimitStartsAsArray) {
   auto container = RoaringContainer::withCapacity(1 << 16);
   EXPECT_EQ(container.getType(), ContainerType::ARRAY);
   container.add(1);
   container.add(5);
   EXPECT_EQ(container.getType(), ContainerType::ARRAY);
   expectValid(container);
}

TEST(RoaringContainer, bitsetFilledByConvertsFewValuesToArray) {
   const auto sparse = RoaringContainer::bitsetFilledBy([](auto words) { words[1] = 0b101; });
   EXPECT_EQ(sparse.getType(), ContainerType::ARRAY);
   EXPECT_EQ(sparse.getCardinality(), 2);
   EXPECT_EQ(toRoaring(sparse), (roaring::Roaring{64, 66}));
   expectValid(sparse);

   // 4097 values, one more than an array container holds
   const auto dense = RoaringContainer::bitsetFilledBy([](auto words) {
      std::ranges::fill(words.first(64), ~uint64_t{0});
      words[64] = 1;
   });
   EXPECT_EQ(dense.getType(), ContainerType::BITSET);
   EXPECT_EQ(dense.getCardinality(), 4097);
   expectValid(dense);
}

// Regression test for #1869: intersecting a run container of at most 4096 values with a sparse
// container that was sized for a whole chunk wrote past the end of a heap buffer.
TEST(RoaringContainer, intersectsSparseChunkSizedContainerWithSmallRun) {
   auto sparse = RoaringContainer::withCapacity(1 << 16);
   sparse.add(10);
   sparse.add(100);
   sparse.add(4000);
   const auto run = RoaringContainer::ofRange(0, 4096);
   ASSERT_EQ(run.getType(), ContainerType::RUN);

   const auto intersection = RoaringContainerView{sparse} & RoaringContainerView{run};
   EXPECT_EQ(toRoaring(intersection), (roaring::Roaring{10, 100, 4000}));
   expectValid(intersection);
}

TEST(RoaringContainer, toOwningIsIndependent) {
   auto source = RoaringContainer::withCapacity(4);
   source.add(1);
   source.add(2);

   auto clone = RoaringContainerView{source}.toOwning();
   EXPECT_NE(ContainerAccess::raw(clone), ContainerAccess::raw(source));
   EXPECT_EQ(clone.getCardinality(), 2);

   // Mutating the clone must not affect the source.
   clone.add(3);
   EXPECT_EQ(clone.getCardinality(), 3);
   EXPECT_EQ(source.getCardinality(), 2);
}

TEST(RoaringContainer, moveTransfersOwnership) {
   auto container = RoaringContainer::withCapacity(4);
   container.add(5);

   auto moved = std::move(container);
   EXPECT_EQ(moved.getCardinality(), 1);
   EXPECT_EQ(toRoaring(moved), roaring::Roaring{5});
}

TEST(RoaringContainer, defaultConstructedIsEmptyAndUsable) {
   RoaringContainer container;
   EXPECT_TRUE(container.empty());
   EXPECT_EQ(container.getCardinality(), 0);
   EXPECT_EQ(container.getType(), ContainerType::ARRAY);
   EXPECT_FALSE(container.contains(0));
   EXPECT_FALSE(container.contains(UINT16_MAX));

   const RoaringContainerView view{container};
   EXPECT_TRUE(view.empty());
   EXPECT_EQ(view.getType(), ContainerType::ARRAY);
   EXPECT_TRUE(view.payload().empty());
   EXPECT_EQ(view.begin(), view.end());
   EXPECT_TRUE(view.toOwning().empty());

   container.add(9);
   EXPECT_TRUE(container.addChecked(4));
   EXPECT_EQ(toRoaring(container), (roaring::Roaring{4, 9}));
}

TEST(RoaringContainer, defaultConstructedSerializationRoundTrip) {
   std::stringstream stream;
   {
      boost::archive::binary_oarchive output_archive(stream);
      output_archive << RoaringContainer{};
   }
   // Deserializing into a non-empty container frees what it held.
   auto restored = makeContainer({1, 2, 3});
   {
      boost::archive::binary_iarchive input_archive(stream);
      input_archive >> restored;
   }
   EXPECT_TRUE(restored.empty());
   EXPECT_EQ(restored.getType(), ContainerType::ARRAY);
   restored.add(8);
   EXPECT_EQ(toRoaring(restored), roaring::Roaring{8});
}

TEST(RoaringContainer, runOptimizeAndShrinkPreservesContents) {
   auto container = RoaringContainer::withCapacity(4);
   for (uint16_t value = 100; value < 200; ++value) {
      container.add(value);
   }
   const auto before = toRoaring(container);
   container.runOptimizeAndShrink();
   EXPECT_EQ(container.getCardinality(), 100);
   EXPECT_EQ(toRoaring(container), before);
}

TEST(RoaringContainerView, mirrorsOwnerAndDoesNotFree) {
   auto owner = RoaringContainer::withCapacity(4);
   owner.add(3);
   owner.add(7);

   const RoaringContainerView view{owner};
   EXPECT_EQ(view.getCardinality(), 2);
   EXPECT_FALSE(view.empty());
   EXPECT_EQ(view.payload().data(), payloadOf(owner));
   EXPECT_EQ(view.getType(), owner.getType());

   // The view is non-owning: when it goes out of scope the owner's container stays valid.
   {
      const RoaringContainerView scoped{owner};
      EXPECT_EQ(scoped.getCardinality(), 2);
   }
   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{3, 7}));
}

TEST(RoaringContainerView, toOwningDeepCopies) {
   auto owner = RoaringContainer::withCapacity(4);
   owner.add(1);
   owner.add(2);

   const RoaringContainerView view{owner};
   RoaringContainer owned = view.toOwning();
   EXPECT_EQ(owned.getCardinality(), 2);

   // Mutating the deep copy must not affect the original owner.
   owned.add(3);
   EXPECT_EQ(owned.getCardinality(), 3);
   EXPECT_EQ(owner.getCardinality(), 2);
   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{1, 2}));
}

TEST(RoaringContainerView, iteratesArrayContainerValuesAscending) {
   auto owner = RoaringContainer::withCapacity(4);
   owner.add(3);
   owner.add(7);
   owner.add(9);

   const RoaringContainerView view{owner};
   EXPECT_EQ(iterate(view), (std::vector<uint16_t>{3, 7, 9}));
}

TEST(RoaringContainerView, iteratesBitsetContainerValuesAscending) {
   // Enough values to force the array container to grow into a bitset container.
   auto owner = RoaringContainer::withCapacity(1);
   const uint16_t count = 20000;
   for (uint16_t value = 0; value < count; ++value) {
      owner.add(value);
   }
   ASSERT_EQ(owner.getType(), ContainerType::BITSET);

   const auto values = iterate(RoaringContainerView{owner});
   ASSERT_EQ(values.size(), count);
   for (uint16_t value = 0; value < count; ++value) {
      EXPECT_EQ(values[value], value);
   }
}

TEST(RoaringContainerView, iteratesRunContainerValuesAscending) {
   // A dense contiguous range run-optimizes into a run container.
   auto owner = RoaringContainer::withCapacity(4);
   for (uint16_t value = 100; value < 200; ++value) {
      owner.add(value);
   }
   owner.runOptimizeAndShrink();
   ASSERT_EQ(owner.getType(), ContainerType::RUN);

   const auto values = iterate(RoaringContainerView{owner});
   ASSERT_EQ(values.size(), 100);
   for (uint16_t offset = 0; offset < 100; ++offset) {
      EXPECT_EQ(values[offset], 100 + offset);
   }
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(RoaringContainerView, iteratorsAtDifferentValuesOfOneRunCompareUnequal) {
   // A single contiguous run: every value of the container lives in run index 0, so an iterator
   // position is only distinguishable by its current value, not by the internal run index.
   auto owner = RoaringContainer::withCapacity(4);
   for (uint16_t value = 100; value < 200; ++value) {
      owner.add(value);
   }
   owner.runOptimizeAndShrink();
   ASSERT_EQ(owner.getType(), ContainerType::RUN);

   const RoaringContainerView view{owner};
   auto first = view.begin();
   auto second = view.begin();
   ++second;

   ASSERT_EQ(*first, 100);
   ASSERT_EQ(*second, 101);
   EXPECT_NE(first, second);
   EXPECT_FALSE(first == second);

   // Advancing a copy must not move the original, and equality must hold again once the copy has
   // been caught up.
   ++first;
   EXPECT_EQ(first, second);
   EXPECT_EQ(*first, *second);

   // Every position within the run must be distinct from every other one.
   for (auto left = view.begin(); left != RoaringContainerView::end(); ++left) {
      for (auto right = view.begin(); right != RoaringContainerView::end(); ++right) {
         EXPECT_EQ(left == right, *left == *right);
      }
   }
}

TEST(RoaringContainerView, algorithmsTerminateCorrectlyWithinOneRun) {
   // Standard algorithms compare iterators for equality; if positions inside a run collapsed onto
   // one another they would stop early or miscount.
   auto owner = RoaringContainer::withCapacity(4);
   for (uint16_t value = 100; value < 200; ++value) {
      owner.add(value);
   }
   owner.runOptimizeAndShrink();
   ASSERT_EQ(owner.getType(), ContainerType::RUN);

   const RoaringContainerView view{owner};
   EXPECT_EQ(std::distance(view.begin(), RoaringContainerView::end()), 100);

   const auto found = std::find(view.begin(), RoaringContainerView::end(), uint16_t{150});
   ASSERT_NE(found, RoaringContainerView::end());
   EXPECT_EQ(*found, 150);
   EXPECT_EQ(std::distance(view.begin(), found), 50);

   EXPECT_EQ(
      std::find(view.begin(), RoaringContainerView::end(), uint16_t{250}),
      RoaringContainerView::end()
   );
}

TEST(RoaringContainerView, emptyViewIteratesAsEmptyRange) {
   const auto owner = RoaringContainer::withCapacity(4);
   const RoaringContainerView view{owner};
   ASSERT_TRUE(view.empty());
   EXPECT_EQ(view.begin(), view.end());
   EXPECT_TRUE(iterate(view).empty());
}

// A default-constructed view has no payload at all (unlike a view of an allocated empty
// container), and is used as such in production, e.g. for chunks without null rows.
TEST(RoaringContainerView, defaultViewIsEmpty) {
   const RoaringContainerView view{};
   EXPECT_EQ(view.getType(), ContainerType::ARRAY);
   EXPECT_EQ(view.payload().data(), nullptr);
   EXPECT_TRUE(view.empty());
   EXPECT_EQ(view.getCardinality(), 0);
   EXPECT_FALSE(view.contains(0));
   EXPECT_FALSE(view.contains(uint16_t{65535}));
   EXPECT_EQ(view.begin(), view.end());
   EXPECT_TRUE(iterate(view).empty());

   auto owned = view.toOwning();
   EXPECT_TRUE(owned.empty());
   owned.add(7);
   EXPECT_EQ(toRoaring(owned), (roaring::Roaring{7}));
}

TEST(RoaringContainer, serializationRoundTrip) {
   auto container = RoaringContainer::withCapacity(4);
   container.add(1);
   container.add(42);
   container.add(1000);
   const auto expected = toRoaring(container);

   std::stringstream stream;
   {
      boost::archive::binary_oarchive output_archive(stream);
      output_archive << container;
   }

   RoaringContainer restored;
   {
      boost::archive::binary_iarchive input_archive(stream);
      input_archive >> restored;
   }

   EXPECT_EQ(restored.getCardinality(), 3);
   EXPECT_EQ(toRoaring(restored), expected);
}

TEST(RoaringContainerSetAlgebra, intersectionKeepsCommonValues) {
   const auto lhs = makeContainer({1, 2, 3, 5, 8});
   const auto rhs = makeContainer({2, 3, 5, 7});

   const RoaringContainer result = RoaringContainerView{lhs} & RoaringContainerView{rhs};
   EXPECT_EQ(result.getCardinality(), 3);
   EXPECT_EQ(toRoaring(result), (roaring::Roaring{2, 3, 5}));
}

TEST(RoaringContainerSetAlgebra, intersectionOfDisjointContainersIsEmpty) {
   const auto lhs = makeContainer({1, 3, 5});
   const auto rhs = makeContainer({2, 4, 6});

   const RoaringContainer result = RoaringContainerView{lhs} & RoaringContainerView{rhs};
   EXPECT_TRUE(result.empty());
   EXPECT_EQ(result.getCardinality(), 0);
   // An empty result must still be a valid owning container, not a container-less object.
   EXPECT_NE(ContainerAccess::raw(result), nullptr);
}

TEST(RoaringContainerSetAlgebra, intersectionWithEmptyOperandIsEmpty) {
   const auto values = makeContainer({1, 2, 3});
   const auto empty = makeContainer({});

   const RoaringContainer empty_rhs = RoaringContainerView{values} & RoaringContainerView{empty};
   EXPECT_TRUE(empty_rhs.empty());
   EXPECT_NE(ContainerAccess::raw(empty_rhs), nullptr);

   const RoaringContainer empty_lhs = RoaringContainerView{empty} & RoaringContainerView{values};
   EXPECT_TRUE(empty_lhs.empty());
   EXPECT_NE(ContainerAccess::raw(empty_lhs), nullptr);
}

TEST(RoaringContainerSetAlgebra, differenceRemovesRhsValues) {
   const auto lhs = makeContainer({1, 2, 3, 4, 5});
   const auto rhs = makeContainer({2, 4});

   const RoaringContainer result = RoaringContainerView{lhs} - RoaringContainerView{rhs};
   EXPECT_EQ(toRoaring(result), (roaring::Roaring{1, 3, 5}));
}

TEST(RoaringContainerSetAlgebra, differenceWithEmptyRhsCopiesLhs) {
   const auto lhs = makeContainer({1, 2, 3});
   const auto empty = makeContainer({});

   const RoaringContainer result = RoaringContainerView{lhs} - RoaringContainerView{empty};
   EXPECT_EQ(toRoaring(result), (roaring::Roaring{1, 2, 3}));
   // The result is an independent owning copy, not a borrow of `lhs`.
   EXPECT_NE(payloadOf(result), payloadOf(lhs));
}

TEST(RoaringContainerSetAlgebra, differenceWithEmptyLhsIsEmpty) {
   const auto empty = makeContainer({});
   const auto rhs = makeContainer({1, 2, 3});

   const RoaringContainer result = RoaringContainerView{empty} - RoaringContainerView{rhs};
   EXPECT_TRUE(result.empty());
   EXPECT_NE(ContainerAccess::raw(result), nullptr);
}

TEST(RoaringContainerSetAlgebra, differenceOfEqualContainersIsEmpty) {
   // The C-API difference produces an empty container here; the "no empty containers" invariant
   // requires it to come back as an empty owning container, not a kept zero-cardinality one.
   const auto values = makeContainer({1, 2, 3});

   const RoaringContainer result = RoaringContainerView{values} - RoaringContainerView{values};
   EXPECT_TRUE(result.empty());
   EXPECT_EQ(result.getCardinality(), 0);
   EXPECT_NE(ContainerAccess::raw(result), nullptr);
}

TEST(RoaringContainerSetAlgebra, unionMergesValues) {
   const auto lhs = makeContainer({1, 3, 5});
   const auto rhs = makeContainer({2, 4, 6});

   const RoaringContainer result = RoaringContainerView{lhs} | RoaringContainerView{rhs};
   EXPECT_EQ(toRoaring(result), (roaring::Roaring{1, 2, 3, 4, 5, 6}));
}

TEST(RoaringContainerSetAlgebra, unionWithEmptyOperandsReturnsTheOther) {
   const auto values = makeContainer({1, 2, 3});
   const auto empty = makeContainer({});

   EXPECT_EQ(
      toRoaring(RoaringContainerView{empty} | RoaringContainerView{values}),
      (roaring::Roaring{1, 2, 3})
   );
   EXPECT_EQ(
      toRoaring(RoaringContainerView{values} | RoaringContainerView{empty}),
      (roaring::Roaring{1, 2, 3})
   );
   const RoaringContainer both_empty = RoaringContainerView{empty} | RoaringContainerView{empty};
   EXPECT_TRUE(both_empty.empty());
   EXPECT_NE(ContainerAccess::raw(both_empty), nullptr);
}

TEST(RoaringContainerSetAlgebra, orIntoBitsetSetsTheValuesOfEveryContainerType) {
   auto array = makeContainer({1, 64, 65, 1000});
   auto run = RoaringContainer::ofRange(60, 200);
   run.runOptimizeAndShrink();
   auto bitset = makeContainer({});
   for (uint32_t value = 0; value < 65536; value += 3) {
      bitset.add(static_cast<uint16_t>(value));
   }
   for (const auto* container : {&array, &run, &bitset}) {
      std::vector<uint64_t> words(BITSET_CONTAINER_WORDS, 0);
      words[0] = 1U << 7U;  // left as it is
      orIntoBitset(
         RoaringContainerView{*container},
         std::span<uint64_t, BITSET_CONTAINER_WORDS>{words.data(), BITSET_CONTAINER_WORDS}
      );
      roaring::Roaring expected = toRoaring(*container);
      expected.add(7);
      roaring::Roaring actual;
      for (uint32_t value = 0; value < 65536; ++value) {
         if (((words[value / 64] >> (value % 64)) & 1U) != 0) {
            actual.add(value);
         }
      }
      EXPECT_EQ(actual, expected);
   }
}

TEST(RoaringContainerSetAlgebra, fastUnionOfNoneOneOrTwoContainers) {
   EXPECT_TRUE(rhydb::roaring_util::fastUnion({}).empty());

   const auto first = makeContainer({1, 3});
   const auto second = makeContainer({2, 3});
   const std::vector<RoaringContainerView> single{RoaringContainerView{first}};
   EXPECT_EQ(toRoaring(rhydb::roaring_util::fastUnion(single)), (roaring::Roaring{1, 3}));

   const std::vector<RoaringContainerView> pair{
      RoaringContainerView{first},
      RoaringContainerView{second},
   };
   EXPECT_EQ(toRoaring(rhydb::roaring_util::fastUnion(pair)), (roaring::Roaring{1, 2, 3}));
}

TEST(RoaringContainerSetAlgebra, fastUnionOfManyMixedContainers) {
   // Bitset, array and run containers, plus empty ones, in a single union.
   std::vector<RoaringContainer> containers;
   roaring::Roaring expected;
   for (uint16_t index = 0; index < 50; ++index) {
      auto container = RoaringContainer::withCapacity(index % 5 == 0 ? 5000 : 4);
      if (index % 7 == 3) {
         containers.push_back(std::move(container));
         continue;
      }
      const uint16_t count = index % 5 == 0 ? 4500 : 3;
      for (uint16_t offset = 0; offset < count; ++offset) {
         const auto value = static_cast<uint16_t>((index * 1000) + offset);
         container.add(value);
         expected.add(value);
      }
      if (index % 5 == 1) {
         container.runOptimizeAndShrink();
      }
      containers.push_back(std::move(container));
   }
   std::vector<RoaringContainerView> views;
   views.reserve(containers.size());
   for (const auto& container : containers) {
      views.emplace_back(container);
   }

   const RoaringContainer united = rhydb::roaring_util::fastUnion(views);
   EXPECT_EQ(toRoaring(united), expected);
   EXPECT_EQ(united.getCardinality(), expected.cardinality());
}

TEST(RoaringContainerSetAlgebra, fastUnionOfManySparseContainersStaysCompact) {
   // The bitset accumulator must be converted back to an array container for a sparse result.
   std::vector<RoaringContainer> containers;
   containers.reserve(100);
   for (uint16_t value = 0; value < 100; ++value) {
      containers.push_back(makeContainer({static_cast<uint16_t>(value * 3)}));
   }
   std::vector<RoaringContainerView> views;
   views.reserve(containers.size());
   for (const auto& container : containers) {
      views.emplace_back(container);
   }

   const RoaringContainer united = rhydb::roaring_util::fastUnion(views);
   EXPECT_EQ(united.getCardinality(), 100);
   EXPECT_EQ(united.getType(), ContainerType::ARRAY);
}

TEST(RoaringContainerSetAlgebra, orAssignAccumulatesInPlace) {
   RoaringContainer accumulator = makeContainer({1, 2});
   const auto addend = makeContainer({2, 3, 4});

   accumulator |= RoaringContainerView{addend};
   EXPECT_EQ(toRoaring(accumulator), (roaring::Roaring{1, 2, 3, 4}));
}

TEST(RoaringContainerSetAlgebra, orAssignIntoEmptyAccumulatorTakesAddend) {
   RoaringContainer accumulator = makeContainer({});
   const auto addend = makeContainer({5, 6});

   accumulator |= RoaringContainerView{addend};
   EXPECT_EQ(toRoaring(accumulator), (roaring::Roaring{5, 6}));
}

TEST(RoaringContainerSetAlgebra, orAssignEmptyAddendLeavesAccumulatorUnchanged) {
   RoaringContainer accumulator = makeContainer({1, 2});
   const auto empty = makeContainer({});

   accumulator |= RoaringContainerView{empty};
   EXPECT_EQ(toRoaring(accumulator), (roaring::Roaring{1, 2}));
}

TEST(RoaringContainerSetAlgebra, orAssignSelfLeavesContainerUnchanged) {
   RoaringContainer accumulator = makeContainer({1, 2, 3});

   accumulator |= RoaringContainerView{accumulator};
   EXPECT_EQ(toRoaring(accumulator), (roaring::Roaring{1, 2, 3}));
}

// The array-array union spills into a bitset once the result exceeds the array container limit, so
// the roaring API hands back a freshly allocated container instead of unioning in place.
TEST(RoaringContainerSetAlgebra, orAssignGrowingBeyondArrayCapacityConvertsToBitset) {
   RoaringContainer accumulator = makeContainer({});
   roaring::Roaring expected;
   for (uint16_t value = 0; value < 3000; ++value) {
      accumulator.add(value);
      expected.add(value);
   }
   RoaringContainer addend = makeContainer({});
   for (uint16_t value = 3000; value < 6000; ++value) {
      addend.add(value);
      expected.add(value);
   }
   ASSERT_EQ(accumulator.getType(), ContainerType::ARRAY);
   ASSERT_EQ(addend.getType(), ContainerType::ARRAY);

   accumulator |= RoaringContainerView{addend};

   EXPECT_EQ(accumulator.getType(), ContainerType::BITSET);
   EXPECT_EQ(accumulator.getCardinality(), 6000);
   EXPECT_EQ(toRoaring(accumulator), expected);
}

// An array accumulator cannot absorb a bitset addend in place either.
TEST(RoaringContainerSetAlgebra, orAssignArrayAccumulatorWithBitsetAddend) {
   RoaringContainer accumulator = makeContainer({1, 60000});
   RoaringContainer addend = makeContainer({});
   roaring::Roaring expected{1, 60000};
   for (uint16_t value = 0; value < 5000; ++value) {
      addend.add(value);
      expected.add(value);
   }
   ASSERT_EQ(accumulator.getType(), ContainerType::ARRAY);
   ASSERT_EQ(addend.getType(), ContainerType::BITSET);

   accumulator |= RoaringContainerView{addend};

   EXPECT_EQ(toRoaring(accumulator), expected);
}

// Run containers union in place, but the result is re-converted to whichever representation is most
// compact, which again may replace the container.
TEST(RoaringContainerSetAlgebra, orAssignRunContainers) {
   RoaringContainer accumulator = makeContainer({});
   RoaringContainer addend = makeContainer({});
   roaring::Roaring expected;
   for (uint16_t value = 0; value < 5000; ++value) {
      accumulator.add(value);
      expected.add(value);
   }
   for (uint16_t value = 4000; value < 9000; ++value) {
      addend.add(value);
      expected.add(value);
   }
   accumulator.runOptimizeAndShrink();
   addend.runOptimizeAndShrink();
   ASSERT_EQ(accumulator.getType(), ContainerType::RUN);
   ASSERT_EQ(addend.getType(), ContainerType::RUN);

   accumulator |= RoaringContainerView{addend};

   EXPECT_EQ(accumulator.getCardinality(), 9000);
   EXPECT_EQ(toRoaring(accumulator), expected);
}

TEST(RoaringContainerSetAlgebra, orAssignAccumulatesRepeatedly) {
   RoaringContainer accumulator = makeContainer({});
   roaring::Roaring expected;
   for (uint16_t offset = 0; offset < 100; ++offset) {
      const RoaringContainer addend = makeContainer({offset, static_cast<uint16_t>(offset + 100)});
      expected.add(offset);
      expected.add(static_cast<uint16_t>(offset + 100));
      accumulator |= RoaringContainerView{addend};
   }

   EXPECT_EQ(toRoaring(accumulator), expected);
}

TEST(CopyOnWriteContainer, borrowsWithoutCopying) {
   auto owner = makeContainer({3, 7, 9});
   const CopyOnWriteContainer cow{RoaringContainerView{owner}};

   // While only reading, it is a zero-copy view: same underlying container, same cardinality.
   EXPECT_EQ(cow.getCardinality(), 3);
   EXPECT_FALSE(cow.empty());
   EXPECT_EQ(cow.view().payload().data(), payloadOf(owner));
}

TEST(CopyOnWriteContainer, unionClonesOnWriteAndLeavesSourceUnchanged) {
   auto owner = makeContainer({1, 2, 3});
   const auto* borrowed = payloadOf(owner);
   CopyOnWriteContainer cow{RoaringContainerView{owner}};
   const auto addend = makeContainer({4});

   cow |= RoaringContainerView{addend};

   // The copy-on-write produced a private owning copy: the borrowed source is untouched ...
   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{1, 2, 3}));
   EXPECT_EQ(payloadOf(owner), borrowed);
   // ... and the container now owns a different container holding the union.
   EXPECT_NE(cow.view().payload().data(), borrowed);
   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{1, 2, 3, 4}));
}

TEST(CopyOnWriteContainer, differenceClonesOnWriteAndLeavesSourceUnchanged) {
   auto owner = makeContainer({1, 2, 3});
   CopyOnWriteContainer cow{RoaringContainerView{owner}};

   cow -= RoaringContainerView{makeContainer({2})};

   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{1, 2, 3}));
   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{1, 3}));
}

TEST(CopyOnWriteContainer, intersectionClonesOnWriteAndLeavesSourceUnchanged) {
   auto owner = makeContainer({1, 2, 3});
   CopyOnWriteContainer cow{RoaringContainerView{owner}};

   cow &= RoaringContainerView{makeContainer({2, 3, 4})};

   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{1, 2, 3}));
   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{2, 3}));
}

TEST(CopyOnWriteContainer, defaultIsEmptyAndUnionTakesAddend) {
   CopyOnWriteContainer cow;
   EXPECT_TRUE(cow.empty());

   cow |= RoaringContainerView{makeContainer({5, 6})};

   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{5, 6}));
}

// Roaring's mixed array/run union reads element 0 of the array operand before checking its
// cardinality. An empty array's buffer holds a stale value there; if it lies below the run it used
// to be merged into the result as a spurious row. Pin the stale slot to 0 so this is deterministic.
TEST(RoaringContainer, unionIntoEmptyArrayIgnoresStaleSlot) {
   auto* array = roaring::internal::array_container_create_given_capacity(1);
   array->array[0] = 0;
   RoaringContainer target = ContainerAccess::adopt(array, 0, ARRAY_CONTAINER_TYPE);
   const RoaringContainer run = ContainerAccess::adopt(
      roaring::internal::run_container_create_range(5, 50), 45, RUN_CONTAINER_TYPE
   );

   target |= RoaringContainerView{run};

   EXPECT_EQ(target.getCardinality(), 45);
   roaring::Roaring expected;
   expected.addRange(5, 50);
   EXPECT_EQ(toRoaring(target), expected);
}

TEST(RoaringContainer, unionWithEmptyArrayAddendLeavesRunUnchanged) {
   RoaringContainer target = ContainerAccess::adopt(
      roaring::internal::run_container_create_range(5, 50), 45, RUN_CONTAINER_TYPE
   );
   auto* array = roaring::internal::array_container_create_given_capacity(1);
   array->array[0] = 0;
   const RoaringContainer empty_addend = ContainerAccess::adopt(array, 0, ARRAY_CONTAINER_TYPE);

   target |= RoaringContainerView{empty_addend};

   EXPECT_EQ(target.getCardinality(), 45);
   roaring::Roaring expected;
   expected.addRange(5, 50);
   EXPECT_EQ(toRoaring(target), expected);
}

TEST(CopyOnWriteContainer, defaultUnionWithRunTakesExactlyTheRun) {
   const RoaringContainer run = ContainerAccess::adopt(
      roaring::internal::run_container_create_range(5, 50), 45, RUN_CONTAINER_TYPE
   );
   CopyOnWriteContainer cow;

   cow |= RoaringContainerView{run};

   EXPECT_EQ(cow.getCardinality(), 45);
   roaring::Roaring expected;
   expected.addRange(5, 50);
   EXPECT_EQ(toRoaring(cow.toOwning()), expected);
}

TEST(CopyOnWriteContainer, defaultViewsAProperlyConstructedEmptyContainer) {
   const CopyOnWriteContainer cow;

   // The default borrows a real, properly-constructed empty container -- not a null handle -- so
   // reads are all well-defined.
   EXPECT_TRUE(cow.empty());
   EXPECT_EQ(cow.getCardinality(), 0);
   EXPECT_NE(cow.view().payload().data(), nullptr);
   EXPECT_EQ(cow.begin(), cow.end());  // iterates as an empty range
}

TEST(CopyOnWriteContainer, defaultToOwningIsAValidEmptyContainer) {
   const CopyOnWriteContainer cow;

   // toOwning on the default clones the shared empty container into an independent, valid empty one
   // (a real allocation, safe to mutate afterwards) rather than dereferencing a null handle.
   RoaringContainer owned = cow.toOwning();
   EXPECT_TRUE(owned.empty());
   EXPECT_NE(ContainerAccess::raw(owned), nullptr);
   owned.add(5);
   EXPECT_EQ(toRoaring(owned), roaring::Roaring{5});
}

TEST(CopyOnWriteContainer, defaultDifferenceAndIntersectionAreSafe) {
   CopyOnWriteContainer cow;

   cow -= RoaringContainerView{makeContainer({1, 2})};  // empty - x stays empty
   EXPECT_TRUE(cow.empty());

   cow &= RoaringContainerView{makeContainer({1, 2})};  // empty & x stays empty
   EXPECT_TRUE(cow.empty());
   EXPECT_NE(ContainerAccess::raw(cow.toOwning()), nullptr);
}

TEST(CopyOnWriteContainer, distinctDefaultsShareTheEmptyContainerButOwnIndependentlyOnWrite) {
   CopyOnWriteContainer first;
   const CopyOnWriteContainer second;

   // Both defaults borrow the same shared empty container.
   EXPECT_EQ(first.view().payload().data(), second.view().payload().data());

   // Writing to one copy-on-writes into its own container, leaving the other (and the shared empty)
   // untouched.
   first |= RoaringContainerView{makeContainer({7})};
   EXPECT_EQ(toRoaring(first.toOwning()), roaring::Roaring{7});
   EXPECT_TRUE(second.empty());
   EXPECT_NE(first.view().payload().data(), second.view().payload().data());
}

TEST(CopyOnWriteContainer, unionWithEmptyIsANoOp) {
   CopyOnWriteContainer cow{makeContainer({1, 2})};
   const auto empty = makeContainer({});

   cow |= RoaringContainerView{empty};

   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{1, 2}));
}

TEST(CopyOnWriteContainer, takesOwnershipAndMutatesInPlace) {
   CopyOnWriteContainer cow{makeContainer({1, 2})};

   cow |= RoaringContainerView{makeContainer({2, 3})};

   EXPECT_EQ(toRoaring(cow.toOwning()), (roaring::Roaring{1, 2, 3}));
}

TEST(CopyOnWriteContainer, copyOfBorrowingReborrowsSameContainer) {
   auto owner = makeContainer({1, 2});
   const CopyOnWriteContainer cow{RoaringContainerView{owner}};

   const CopyOnWriteContainer copy = cow;  // NOLINT(performance-unnecessary-copy-initialization)

   // A borrowing copy re-borrows the same underlying container rather than cloning it.
   EXPECT_EQ(copy.view().payload().data(), payloadOf(owner));
}

TEST(CopyOnWriteContainer, copyOfOwningDeepCopiesAndIsIndependent) {
   const CopyOnWriteContainer owned{makeContainer({1, 2})};
   CopyOnWriteContainer copy = owned;

   // Mutating the copy must not affect the original owning container.
   copy |= RoaringContainerView{makeContainer({3})};

   EXPECT_EQ(toRoaring(owned.toOwning()), (roaring::Roaring{1, 2}));
   EXPECT_EQ(toRoaring(copy.toOwning()), (roaring::Roaring{1, 2, 3}));
   EXPECT_NE(owned.view().payload().data(), copy.view().payload().data());
}

TEST(CopyOnWriteContainer, toOwningDeepCopiesTheBorrowedContainer) {
   auto owner = makeContainer({1, 2});
   const CopyOnWriteContainer cow{RoaringContainerView{owner}};

   RoaringContainer owned = cow.toOwning();
   owned.add(3);

   // The extracted container is independent of the borrowed source.
   EXPECT_EQ(toRoaring(owner), (roaring::Roaring{1, 2}));
   EXPECT_EQ(toRoaring(owned), (roaring::Roaring{1, 2, 3}));
}

TEST(CopyOnWriteContainer, iteratesCurrentContentAscending) {
   const CopyOnWriteContainer cow{makeContainer({9, 3, 7})};

   std::vector<uint16_t> values;
   for (const uint16_t value : cow) {
      values.push_back(value);
   }
   EXPECT_EQ(values, (std::vector<uint16_t>{3, 7, 9}));
}

TEST(RoaringContainer, ofRangeHoldsExactlyTheRange) {
   const auto container = RoaringContainer::ofRange(3, 7);
   EXPECT_EQ(container.getCardinality(), 4);
   EXPECT_EQ(iterate(RoaringContainerView{container}), (std::vector<uint16_t>{3, 4, 5, 6}));

   EXPECT_TRUE(RoaringContainer::ofRange(5, 5).empty());
   EXPECT_EQ(RoaringContainer::ofRange(0, 1U << 16).getCardinality(), 1U << 16);
}

TEST(RoaringContainer, complementFlipsWithinTheUniverse) {
   const auto container = makeContainer({0, 2, 4});
   const auto result = rhydb::roaring_util::complement(RoaringContainerView{container}, 6);
   EXPECT_EQ(iterate(RoaringContainerView{result}), (std::vector<uint16_t>{1, 3, 5}));
}

TEST(RoaringContainer, complementOfEmptyAndFullContainers) {
   const auto empty = makeContainer({});
   EXPECT_EQ(rhydb::roaring_util::complement(RoaringContainerView{empty}, 4).getCardinality(), 4);

   const auto full = RoaringContainer::ofRange(0, 1U << 16);
   EXPECT_TRUE(rhydb::roaring_util::complement(RoaringContainerView{full}, 1U << 16).empty());
}

namespace {

// The values of the half-open ranges `ranges`, in ascending order.
std::vector<uint16_t> valuesInRanges(std::initializer_list<std::pair<uint32_t, uint32_t>> ranges) {
   std::vector<uint16_t> values;
   for (const auto& [begin, end] : ranges) {
      values.reserve(values.size() + (end - begin));
      for (uint32_t value = begin; value < end; ++value) {
         values.push_back(static_cast<uint16_t>(value));
      }
   }
   return values;
}

// Few long runs (so a run container is the most compact form), partially overlapping between the
// two sets.
// For a bitset, the sets also hold every other value of a range (overlapping between the two
// sets), so that they hold more values than an array container can and are not made of few runs.
std::vector<uint16_t> withScatteredValuesIfBitset(
   std::vector<uint16_t> values,
   ContainerType type,
   uint32_t scattered_begin
) {
   if (type == ContainerType::BITSET) {
      const uint32_t scattered_count = roaring::internal::DEFAULT_MAX_SIZE + 100;
      for (uint32_t index = 0; index < scattered_count; ++index) {
         values.push_back(static_cast<uint16_t>(scattered_begin + (2 * index)));
      }
      std::ranges::sort(values);
   }
   return values;
}

std::vector<uint16_t> lhsValues(ContainerType type) {
   return withScatteredValuesIfBitset(
      valuesInRanges({{0, 50}, {1000, 1100}, {40000, 40300}}), type, 10000
   );
}

std::vector<uint16_t> rhsValues(ContainerType type) {
   return withScatteredValuesIfBitset(
      valuesInRanges({{25, 75}, {1050, 1060}, {50000, 50200}}), type, 12000
   );
}

// Builds a container holding `values` in the representation `type`.
RoaringContainer makeTyped(const std::vector<uint16_t>& values, ContainerType type) {
   // A bitset's values are too many for an array container, so adding them turns it into a bitset
   auto container = RoaringContainer::withCapacity(static_cast<int32_t>(values.size()));
   for (const uint16_t value : values) {
      container.add(value);
   }
   if (type == ContainerType::RUN) {
      container.runOptimizeAndShrink();
   }
   EXPECT_EQ(container.getType(), type);
   return container;
}

roaring::Roaring toRoaring(RoaringContainerView view) {
   return toRoaring(view.toOwning());
}

roaring::Roaring roaringOf(const std::vector<uint16_t>& values) {
   roaring::Roaring bitmap;
   for (const uint16_t value : values) {
      bitmap.add(value);
   }
   return bitmap;
}

std::string_view typeName(ContainerType type) {
   switch (type) {
      case ContainerType::BITSET:
         return "Bitset";
      case ContainerType::ARRAY:
         return "Array";
      case ContainerType::RUN:
         return "Run";
   }
   return "Unknown";
}

const auto ALL_TYPES =
   ::testing::Values(ContainerType::BITSET, ContainerType::ARRAY, ContainerType::RUN);

class RoaringContainerPerType : public ::testing::TestWithParam<ContainerType> {};

class RoaringContainerPerTypePair
    : public ::testing::TestWithParam<std::tuple<ContainerType, ContainerType>> {};

}  // namespace

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST_P(RoaringContainerPerType, viewMirrorsContainer) {
   const auto values = lhsValues(GetParam());
   const auto container = makeTyped(values, GetParam());
   const RoaringContainerView view{container};

   EXPECT_EQ(view.getType(), GetParam());
   EXPECT_EQ(view.getCardinality(), values.size());
   EXPECT_EQ(view.sizeInBytes(), container.sizeInBytes());
   EXPECT_EQ(iterate(view), values);
   size_t contains_mismatches = 0;
   for (uint32_t value = 0; value < (1U << 16); ++value) {
      const auto low = static_cast<uint16_t>(value);
      contains_mismatches += view.contains(low) != container.contains(low) ? 1 : 0;
   }
   EXPECT_EQ(contains_mismatches, 0);
   EXPECT_EQ(toRoaring(view), roaringOf(values));
}

TEST_P(RoaringContainerPerType, iteratorOutlivesTheView) {
   const auto container = makeTyped(lhsValues(GetParam()), GetParam());
   RoaringContainerView::ConstIterator iterator;
   {
      const RoaringContainerView view{container};
      iterator = view.begin();
   }
   // The iterator carries its own copy of the header, so it keeps working once the view is gone.
   std::vector<uint16_t> values;
   for (; iterator != RoaringContainerView::end(); ++iterator) {
      values.push_back(*iterator);
   }
   EXPECT_EQ(values, lhsValues(GetParam()));
}

TEST_P(RoaringContainerPerType, toOwningCopiesRepresentationAndValues) {
   const auto container = makeTyped(lhsValues(GetParam()), GetParam());
   auto copy = RoaringContainerView{container}.toOwning();

   EXPECT_EQ(copy.getType(), GetParam());
   EXPECT_EQ(copy.getCardinality(), container.getCardinality());
   EXPECT_EQ(toRoaring(copy), roaringOf(lhsValues(GetParam())));
   copy.addChecked(60000);
   EXPECT_FALSE(container.contains(60000));
}

TEST_P(RoaringContainerPerType, complementWithinTheUniverse) {
   const auto container = makeTyped(lhsValues(GetParam()), GetParam());
   const auto result = rhydb::roaring_util::complement(RoaringContainerView{container}, 1U << 16);

   roaring::Roaring expected;
   expected.addRange(0, 1U << 16);
   expected -= roaringOf(lhsValues(GetParam()));
   EXPECT_EQ(toRoaring(result), expected);
   EXPECT_EQ(result.getCardinality(), expected.cardinality());
}

TEST_P(RoaringContainerPerType, defaultViewAsEitherOperand) {
   const auto values = lhsValues(GetParam());
   const auto container = makeTyped(values, GetParam());
   const RoaringContainerView view{container};
   const RoaringContainerView empty{};

   EXPECT_TRUE((view & empty).empty());
   EXPECT_TRUE((empty & view).empty());
   EXPECT_EQ(rhydb::roaring_util::andCardinality(view, empty), 0);
   EXPECT_EQ(rhydb::roaring_util::andCardinality(empty, view), 0);
   EXPECT_EQ(toRoaring(view - empty), roaringOf(values));
   EXPECT_TRUE((empty - view).empty());
   EXPECT_EQ(toRoaring(view | empty), roaringOf(values));
   EXPECT_EQ(toRoaring(empty | view), roaringOf(values));

   const std::vector<RoaringContainerView> views{empty, view, empty};
   EXPECT_EQ(toRoaring(rhydb::roaring_util::fastUnion(views)), roaringOf(values));
   EXPECT_EQ(rhydb::roaring_util::complement(empty, 1U << 16).getCardinality(), 1U << 16);

   auto accumulator = view.toOwning();
   accumulator |= empty;
   accumulator -= empty;
   EXPECT_EQ(toRoaring(accumulator), roaringOf(values));

   auto from_empty = empty.toOwning();
   from_empty |= view;
   EXPECT_EQ(toRoaring(from_empty), roaringOf(values));
}

INSTANTIATE_TEST_SUITE_P(AllTypes, RoaringContainerPerType, ALL_TYPES, [](const auto& info) {
   return std::string{typeName(info.param)};
});

namespace {

// The operands of the binary operation tests, in the representations the test parameter names.
struct Operands {
   RoaringContainer lhs;
   RoaringContainer rhs;
   roaring::Roaring lhs_set;
   roaring::Roaring rhs_set;

   explicit Operands(std::tuple<ContainerType, ContainerType> types)
       : lhs(makeTyped(lhsValues(std::get<0>(types)), std::get<0>(types))),
         rhs(makeTyped(rhsValues(std::get<1>(types)), std::get<1>(types))),
         lhs_set(roaringOf(lhsValues(std::get<0>(types)))),
         rhs_set(roaringOf(rhsValues(std::get<1>(types)))) {}

   [[nodiscard]] RoaringContainerView lhsView() const { return RoaringContainerView{lhs}; }
   [[nodiscard]] RoaringContainerView rhsView() const { return RoaringContainerView{rhs}; }
};

}  // namespace

TEST_P(RoaringContainerPerTypePair, setOperatorsMatchRoaring) {
   const Operands operands{GetParam()};
   const auto& [lhs, rhs, lhs_set, rhs_set] = operands;

   const auto intersection = operands.lhsView() & operands.rhsView();
   EXPECT_EQ(toRoaring(intersection), lhs_set & rhs_set);
   EXPECT_EQ(intersection.getCardinality(), (lhs_set & rhs_set).cardinality());
   EXPECT_EQ(
      andCardinality(operands.lhsView(), operands.rhsView()), (lhs_set & rhs_set).cardinality()
   );

   const auto difference = operands.lhsView() - operands.rhsView();
   EXPECT_EQ(toRoaring(difference), lhs_set - rhs_set);
   EXPECT_EQ(difference.getCardinality(), (lhs_set - rhs_set).cardinality());

   const auto union_result = operands.lhsView() | operands.rhsView();
   EXPECT_EQ(toRoaring(union_result), lhs_set | rhs_set);
   EXPECT_EQ(union_result.getCardinality(), (lhs_set | rhs_set).cardinality());

   // The operands are left untouched.
   EXPECT_EQ(toRoaring(operands.lhsView()), lhs_set);
   EXPECT_EQ(toRoaring(operands.rhsView()), rhs_set);
}

TEST_P(RoaringContainerPerTypePair, compoundAssignmentsMatchRoaring) {
   const Operands operands{GetParam()};
   const auto& [lhs, rhs, lhs_set, rhs_set] = operands;

   auto or_assigned = operands.lhsView().toOwning();
   or_assigned |= operands.rhsView();
   EXPECT_EQ(toRoaring(or_assigned), lhs_set | rhs_set);
   EXPECT_EQ(or_assigned.getCardinality(), (lhs_set | rhs_set).cardinality());

   auto subtract_assigned = operands.lhsView().toOwning();
   subtract_assigned -= operands.rhsView();
   EXPECT_EQ(toRoaring(subtract_assigned), lhs_set - rhs_set);
   EXPECT_EQ(subtract_assigned.getCardinality(), (lhs_set - rhs_set).cardinality());

   CopyOnWriteContainer cow{operands.lhsView()};
   cow &= operands.rhsView();
   EXPECT_EQ(toRoaring(cow.view()), lhs_set & rhs_set);
   EXPECT_EQ(toRoaring(operands.lhsView()), lhs_set);
}

TEST_P(RoaringContainerPerTypePair, fastUnionMatchesRoaring) {
   const Operands operands{GetParam()};

   const std::vector<RoaringContainerView> views{
      operands.lhsView(),
      operands.rhsView(),
      operands.lhsView(),
   };
   EXPECT_EQ(toRoaring(rhydb::roaring_util::fastUnion(views)), operands.lhs_set | operands.rhs_set);
}

TEST_P(RoaringContainerPerTypePair, subsetRanksAreRanksInLhs) {
   const Operands operands{GetParam()};

   // The 1-based ranks within lhs of the values both hold.
   std::vector<uint64_t> expected_ranks;
   for (const uint32_t value : operands.lhs_set & operands.rhs_set) {
      expected_ranks.push_back(operands.lhs_set.rank(value));
   }
   EXPECT_EQ(
      rhydb::roaring_util::roaringSubsetRanks(operands.lhsView(), operands.rhsView(), 0),
      expected_ranks
   );
}

TEST_P(RoaringContainerPerTypePair, bitmapBuilderUnitesContainersOfOneKey) {
   const Operands operands{GetParam()};

   BitmapBuilderByContainer builder;
   builder.addContainer(3, operands.lhsView());
   builder.addContainer(3, operands.rhsView());

   roaring::Roaring expected;
   for (const uint32_t value : operands.lhs_set | operands.rhs_set) {
      expected.add((3U << 16U) + value);
   }
   EXPECT_EQ(std::move(builder).getBitmap(), expected);
}

INSTANTIATE_TEST_SUITE_P(
   AllTypePairs,
   RoaringContainerPerTypePair,
   ::testing::Combine(ALL_TYPES, ALL_TYPES),
   [](const auto& info) {
      return std::string{typeName(std::get<0>(info.param))} +
             std::string{typeName(std::get<1>(info.param))};
   }
);

TEST(RoaringContainer, bitsetFilledByHoldsTheWrittenBits) {
   const auto container = RoaringContainer::bitsetFilledBy(
      [](std::span<uint64_t, rhydb::roaring_util::BITSET_CONTAINER_WORDS> words) {
         words[0] = 0b1011;
         words[1023] = uint64_t{1} << 63U;
      }
   );
   // Too few values for a bitset container
   EXPECT_EQ(container.getType(), ContainerType::ARRAY);
   EXPECT_EQ(container.getCardinality(), 4);
   EXPECT_EQ(iterate(RoaringContainerView{container}), (std::vector<uint16_t>{0, 1, 3, 65535}));
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(RoaringInterop, containerViewsViewEveryContainerOfABitmap) {
   roaring::Roaring bitmap;
   bitmap.addRange(5, 5000);     // run
   bitmap.add((1U << 16U) + 7);  // array
   for (uint32_t value = 0; value < 10000; value += 2) {
      bitmap.add((3U << 16U) + value);  // bitset
   }
   bitmap.runOptimize();

   const auto views = rhydb::roaring_util::containerViews(bitmap);
   ASSERT_EQ(views.size(), 3);
   EXPECT_EQ(views[0].first, 0);
   EXPECT_EQ(views[0].second.getType(), ContainerType::RUN);
   EXPECT_EQ(views[1].first, 1);
   EXPECT_EQ(views[1].second.getType(), ContainerType::ARRAY);
   EXPECT_EQ(views[2].first, 3);
   EXPECT_EQ(views[2].second.getType(), ContainerType::BITSET);

   roaring::Roaring rebuilt;
   uint64_t total = 0;
   for (const auto& [key, view] : views) {
      total += view.getCardinality();
      rhydb::roaring_util::appendTo(rebuilt, key, view.toOwning());
   }
   EXPECT_EQ(total, bitmap.cardinality());
   EXPECT_EQ(rebuilt, bitmap);
}

TEST(RoaringInterop, containerViewsSeeThroughSharedContainers) {
   roaring::Roaring original;
   original.setCopyOnWrite(true);
   original.addRange(5, 5000);
   original.add((1U << 16U) + 7);
   original.runOptimize();
   // With copy-on-write, copying a bitmap shares its containers between the copies.
   const roaring::Roaring copy = original;
   ASSERT_EQ(copy.roaring.high_low_container.typecodes[0], SHARED_CONTAINER_TYPE);

   const auto views = rhydb::roaring_util::containerViews(copy);
   ASSERT_EQ(views.size(), 2);
   EXPECT_EQ(views[0].second.getType(), ContainerType::RUN);
   EXPECT_EQ(views[0].second.getCardinality(), 4995);
   EXPECT_EQ(views[1].second.getType(), ContainerType::ARRAY);
   EXPECT_EQ(iterate(views[1].second), (std::vector<uint16_t>{7}));
}

TEST(RoaringInterop, releaseContainersMovesOutAndLeavesTheBitmapEmpty) {
   roaring::Roaring bitmap{1, 2, (2U << 16U) + 3};

   auto containers = rhydb::roaring_util::releaseContainers(std::move(bitmap));
   EXPECT_TRUE(bitmap.isEmpty());  // NOLINT(bugprone-use-after-move)
   ASSERT_EQ(containers.size(), 2);
   EXPECT_EQ(containers[0].first, 0);
   EXPECT_EQ(iterate(RoaringContainerView{containers[0].second}), (std::vector<uint16_t>{1, 2}));
   EXPECT_EQ(containers[1].first, 2);
   EXPECT_EQ(iterate(RoaringContainerView{containers[1].second}), (std::vector<uint16_t>{3}));
}

TEST(RoaringInterop, releaseContainersCopiesSharedContainers) {
   roaring::Roaring original;
   original.setCopyOnWrite(true);
   original.addRange(5, 5000);
   original.runOptimize();
   roaring::Roaring copy = original;
   ASSERT_EQ(copy.roaring.high_low_container.typecodes[0], SHARED_CONTAINER_TYPE);

   auto containers = rhydb::roaring_util::releaseContainers(std::move(copy));
   ASSERT_EQ(containers.size(), 1);
   EXPECT_EQ(containers[0].second.getType(), ContainerType::RUN);
   containers[0].second.addChecked(9000);

   // The released container is private: the bitmap it was shared with is unaffected, and both
   // free their storage independently (checked by ASAN).
   EXPECT_EQ(containers[0].second.getCardinality(), 4996);
   EXPECT_EQ(original.cardinality(), 4995);
   EXPECT_FALSE(original.contains(9000));
}

TEST(RoaringInterop, appendToDropsEmptyContainers) {
   roaring::Roaring bitmap;
   rhydb::roaring_util::appendTo(bitmap, 0, makeContainer({4}));
   rhydb::roaring_util::appendTo(bitmap, 1, makeContainer({}));
   rhydb::roaring_util::appendTo(bitmap, 5, makeContainer({6}));

   EXPECT_EQ(bitmap.roaring.high_low_container.size, 2);
   EXPECT_EQ(bitmap, (roaring::Roaring{4, (5U << 16U) + 6}));
}

namespace {

// A flat, pointer-free buffer of container payloads, each stored 8-byte aligned, as the buffered
// sequence index stores them.
class FlatPayloadBuffer {
   struct Entry {
      ContainerType type;
      uint32_t cardinality;
      size_t offset_in_words;
      size_t size_in_bytes;
   };
   std::vector<uint64_t> words;
   std::vector<Entry> entries;

  public:
   // Copies the payload of `view` into the buffer and returns its index.
   size_t append(RoaringContainerView view) {
      const auto payload = view.payload();
      const size_t offset_in_words = words.size();
      words.resize(offset_in_words + ((payload.size() + 7) / 8));
      std::ranges::copy(payload, reinterpret_cast<std::byte*>(words.data() + offset_in_words));
      entries.push_back({
         .type = view.getType(),
         .cardinality = view.getCardinality(),
         .offset_in_words = offset_in_words,
         .size_in_bytes = payload.size(),
      });
      return entries.size() - 1;
   }

   // The buffer must not be appended to while the returned view is in use.
   [[nodiscard]] RoaringContainerView view(size_t index) const {
      const Entry& entry = entries.at(index);
      return RoaringContainerView::fromPayload(
         entry.type,
         entry.cardinality,
         std::span{
            reinterpret_cast<const std::byte*>(words.data() + entry.offset_in_words),
            entry.size_in_bytes,
         }
      );
   }
};

// Applies every operation on views to `lhs` and `rhs`, collecting the results as bitmaps keyed by
// the 2^16 block 0.
std::vector<roaring::Roaring> applyAllOperations(
   RoaringContainerView lhs,
   RoaringContainerView rhs
) {
   std::vector<roaring::Roaring> results;
   results.push_back(toRoaring(lhs & rhs));
   results.push_back(toRoaring(lhs - rhs));
   results.push_back(toRoaring(lhs | rhs));
   results.push_back(roaring::Roaring{andCardinality(lhs, rhs)});
   results.push_back(toRoaring(rhydb::roaring_util::complement(lhs, 1U << 16)));
   results.push_back(toRoaring(rhydb::roaring_util::fastUnion(std::vector{lhs, rhs, lhs})));

   auto or_assigned = lhs.toOwning();
   or_assigned |= rhs;
   results.push_back(toRoaring(or_assigned));
   auto subtract_assigned = lhs.toOwning();
   subtract_assigned -= rhs;
   results.push_back(toRoaring(subtract_assigned));
   CopyOnWriteContainer cow{lhs};
   cow &= rhs;
   results.push_back(toRoaring(cow.view()));

   roaring::Roaring ranks;
   for (const uint64_t rank : rhydb::roaring_util::roaringSubsetRanks(lhs, rhs, 0)) {
      ranks.add(static_cast<uint32_t>(rank));
   }
   results.push_back(ranks);

   BitmapBuilderByContainer builder;
   builder.addContainer(0, lhs);
   builder.addContainer(0, rhs);
   results.push_back(std::move(builder).getBitmap());

   roaring::Roaring contained;
   for (uint32_t value = 0; value < (1U << 16); ++value) {
      if (lhs.contains(static_cast<uint16_t>(value))) {
         contained.add(value);
      }
   }
   results.push_back(contained);
   results.push_back(roaringOf(iterate(lhs)));
   results.push_back(roaring::Roaring{static_cast<uint32_t>(lhs.sizeInBytes())});
   return results;
}

}  // namespace

TEST_P(RoaringContainerPerType, payloadRoundTripsThroughAFlatBuffer) {
   const auto container = makeTyped(lhsValues(GetParam()), GetParam());
   const RoaringContainerView owned_view{container};

   FlatPayloadBuffer buffer;
   const size_t index = buffer.append(owned_view);
   const RoaringContainerView flat_view = buffer.view(index);

   EXPECT_NE(flat_view.payload().data(), owned_view.payload().data());
   EXPECT_TRUE(std::ranges::equal(flat_view.payload(), owned_view.payload()));
   EXPECT_EQ(flat_view.getType(), GetParam());
   EXPECT_EQ(flat_view.getCardinality(), container.getCardinality());
   EXPECT_EQ(flat_view.sizeInBytes(), container.sizeInBytes());
   EXPECT_EQ(iterate(flat_view), lhsValues(GetParam()));
   EXPECT_EQ(toRoaring(flat_view.toOwning()), roaringOf(lhsValues(GetParam())));
}

TEST_P(RoaringContainerPerType, payloadOfAContainerOwnedByARoaringBitmap) {
   const auto container = makeTyped(lhsValues(GetParam()), GetParam());
   roaring::Roaring bitmap;
   rhydb::roaring_util::appendTo(bitmap, 7, RoaringContainerView{container}.toOwning());
   const auto views = rhydb::roaring_util::containerViews(bitmap);
   ASSERT_EQ(views.size(), 1);

   FlatPayloadBuffer buffer;
   const RoaringContainerView flat_view = buffer.view(buffer.append(views[0].second));
   EXPECT_TRUE(std::ranges::equal(flat_view.payload(), RoaringContainerView{container}.payload()));
   EXPECT_EQ(iterate(flat_view), lhsValues(GetParam()));
}

TEST_P(RoaringContainerPerTypePair, flatPayloadViewsBehaveLikeOwnedViews) {
   const Operands operands{GetParam()};

   FlatPayloadBuffer buffer;
   const size_t lhs_index = buffer.append(operands.lhsView());
   const size_t rhs_index = buffer.append(operands.rhsView());

   const auto expected = applyAllOperations(operands.lhsView(), operands.rhsView());
   EXPECT_EQ(applyAllOperations(buffer.view(lhs_index), buffer.view(rhs_index)), expected);
   EXPECT_EQ(applyAllOperations(buffer.view(lhs_index), operands.rhsView()), expected);
   EXPECT_EQ(applyAllOperations(operands.lhsView(), buffer.view(rhs_index)), expected);
}

TEST(RoaringContainerView, emptyArrayPayload) {
   const auto view = RoaringContainerView::fromPayload(ContainerType::ARRAY, 0, {});
   EXPECT_TRUE(view.empty());
   EXPECT_TRUE(view.payload().empty());
   EXPECT_EQ(view.begin(), view.end());
   EXPECT_TRUE(view.toOwning().empty());
}

TEST(RoaringContainerView, fromPayloadRejectsMismatchedSizeOrAlignment) {
   alignas(8) std::array<std::byte, 8200> storage{};
   const std::span<const std::byte> bytes{storage};

   // Wrong sizes.
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::BITSET, 0, bytes.first(8)),
      std::runtime_error
   );
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::ARRAY, 3, bytes.first(4)),
      std::runtime_error
   );
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::RUN, 1, bytes.first(6)),
      std::runtime_error
   );
   // Misaligned payloads: bitsets need 8 bytes, arrays and runs 2 bytes.
   EXPECT_THROW(
      std::ignore =
         RoaringContainerView::fromPayload(ContainerType::BITSET, 0, bytes.subspan(2, 8192)),
      std::runtime_error
   );
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::ARRAY, 1, bytes.subspan(1, 2)),
      std::runtime_error
   );
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::RUN, 1, bytes.subspan(1, 4)),
      std::runtime_error
   );
   // Unknown type.
   EXPECT_THROW(
      std::ignore = RoaringContainerView::fromPayload(
         static_cast<ContainerType>(SHARED_CONTAINER_TYPE), 0, {}
      ),
      std::runtime_error
   );
   // The same payloads, correctly aligned and sized, are accepted.
   EXPECT_NO_THROW(
      std::ignore =
         RoaringContainerView::fromPayload(ContainerType::BITSET, 0, bytes.subspan(8, 8192))
   );
   EXPECT_NO_THROW(
      std::ignore = RoaringContainerView::fromPayload(ContainerType::ARRAY, 1, bytes.subspan(2, 2))
   );
}

// Payloads read from outside are checked down to their content, which roaring trusts: a bitset
// whose cardinality is not its number of set bits, or a run reaching past 2^16, would make it
// write out of bounds.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(RoaringContainerView, fromUntrustedPayloadChecksTheContent) {
   // The type, the cardinality, the payload as `uint16_t`s (a bitset's padded to 8192 bytes) and
   // the expected error, empty if the payload is valid
   using Case = std::tuple<ContainerType, uint32_t, std::vector<uint16_t>, std::string>;
   const std::vector<Case> cases{
      {ContainerType::BITSET, 3, {0b1011}, ""},
      {ContainerType::BITSET, 4, {0b1011}, "3 set bits"},
      {ContainerType::BITSET, 0, {}, ""},
      {ContainerType::ARRAY, 3, {1, 5, 65535}, ""},
      {ContainerType::ARRAY, 3, {1, 5, 5}, "not strictly ascending"},
      {ContainerType::ARRAY, 2, {5, 1}, "not strictly ascending"},
      {ContainerType::ARRAY, 2, {1}, "does not match"},
      // Runs as {value, length - 1} pairs
      {ContainerType::RUN, 4, {0, 1, 3, 0, 65535, 0}, ""},
      {ContainerType::RUN, 65536, {0, 65535}, ""},
      {ContainerType::RUN, 4, {0, 1, 3, 0}, "runs of 3 values"},
      {ContainerType::RUN, 4, {0, 1, 2, 0}, "not ascending, disjoint and apart"},
      {ContainerType::RUN, 4, {0, 2, 1, 0}, "not ascending, disjoint and apart"},
      {ContainerType::RUN, 3, {5, 0, 1, 1}, "not ascending, disjoint and apart"},
      {ContainerType::RUN, 2, {65535, 1}, "beyond 2^16"},
      {ContainerType::RUN, 1, {0}, "does not match"},
      {ContainerType::ARRAY, 70000, {}, "exceeds 2^16"},
      {static_cast<ContainerType>(SHARED_CONTAINER_TYPE), 0, {}, "unknown container type"},
   };
   for (const auto& [type, cardinality, values, error] : cases) {
      std::vector<uint64_t> storage(rhydb::roaring_util::BITSET_CONTAINER_WORDS, 0);
      std::memcpy(storage.data(), values.data(), values.size() * sizeof(uint16_t));
      const size_t size = type == ContainerType::BITSET ? storage.size() * sizeof(uint64_t)
                                                        : values.size() * sizeof(uint16_t);
      const std::span<const std::byte> payload{
         reinterpret_cast<const std::byte*>(storage.data()),  // NOLINT(*-reinterpret-cast)
         size,
      };
      const auto view = RoaringContainerView::fromUntrustedPayload(type, cardinality, payload);
      SCOPED_TRACE(::testing::Message() << "type " << static_cast<int>(type) << ", " << error);
      if (error.empty()) {
         ASSERT_TRUE(view.has_value()) << view.error();
         EXPECT_EQ(iterate(*view).size(), cardinality);
      } else {
         ASSERT_FALSE(view.has_value());
         EXPECT_NE(view.error().find(error), std::string::npos) << view.error();
      }
   }
}
