#include "rhydb/query_engine/filter/operators/threshold.h"

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "evobench/evobench.hpp"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/string_utils.h"
#include "rhydb/query_engine/filter/operators/complement.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/query_compilation_exception.h"
#include "rhydb/roaring_util/roaring_container.h"

namespace rhydb::query_engine::filter::operators {

Threshold::Threshold(
   OperatorVector&& non_negated_children,
   OperatorVector&& negated_children,
   uint32_t number_of_matchers,
   bool match_exactly,
   storage::column::RowLayout row_layout
)
    : Operator(std::move(row_layout)),
      non_negated_children(std::move(non_negated_children)),
      negated_children(std::move(negated_children)),
      number_of_matchers(number_of_matchers),
      match_exactly(match_exactly) {
   if (number_of_matchers >= this->non_negated_children.size() + this->negated_children.size()) {
      throw QueryCompilationException(
         "Compilation Error: number_of_matchers must be less than the number of children of a "
         "threshold expression"
      );
   }
   if (number_of_matchers == 0) {
      throw QueryCompilationException(
         "Compilation Error: number_of_matchers must be greater than zero"
      );
   }
}

Threshold::~Threshold() noexcept = default;

std::string Threshold::toString() const {
   std::string res = "Threshold(";
   if (match_exactly) {
      res += '=';
   } else {
      res += ">=";
   }
   res += fmt::format("{}-of ", number_of_matchers);

   res += "non_negated: (" + joinWithLimit(non_negated_children) + ") ";
   res += "negated: (" + joinWithLimit(negated_children) + ") ";
   res += ')';
   return res;
}

Type Threshold::type() const {
   return THRESHOLD;
}

namespace {

using roaring_util::CopyOnWriteContainer;
using roaring_util::RoaringContainer;
using roaring_util::RoaringContainerView;

/// The table of the threshold's dynamic program over one chunk: after adding the first `i + 1`
/// children, entry `j` holds the rows that at least `j + 1` of them match, for the entries that can
/// still affect the result. Entries above `highest_reached` are empty, as no row has been matched
/// that often yet. When the children are sparse, most entries stay empty, so they are skipped
/// instead of combining empty containers.
class MatchCounts {
   std::vector<CopyOnWriteContainer> entries;
   int highest_reached = -1;
   int number_of_matchers;
   int child_count;
   uint32_t chunk_size;

   void markReached(int entry) {
      if (!entries[entry].empty()) {
         highest_reached = std::max(highest_reached, entry);
      }
   }

   void addRows(int entry, RoaringContainer rows) {
      if (entries[entry].empty()) {
         entries[entry] = CopyOnWriteContainer{std::move(rows)};
      } else if (!rows.empty()) {
         entries[entry] |= RoaringContainerView{rows};
      }
      markReached(entry);
   }

   // NOLINTBEGIN(readability-identifier-length)
   /// The entries to update when adding the `i`-th child, from `highestEntry(i)` down to (but
   /// excluding) `lowestEntry(i)`:
   /// positions higher than (i-1) cannot have been reached yet, are therefore all 0s and the
   /// conjunction would return 0
   /// positions lower than (n-1) - (k-i) are unable to affect the result, because only (k-i)
   /// iterations are left
   [[nodiscard]] int highestEntry(int i) const {
      return std::min({static_cast<int>(entries.size()) - 1, i, highest_reached + 1});
   }

   [[nodiscard]] int lowestEntry(int i) const {
      return std::max(0, number_of_matchers - child_count + i - 1);
   }

   /// Whether entry 0 can still affect the result, as `k - i` children are left
   [[nodiscard]] bool firstEntryMatters(int i) const {
      return child_count - i > number_of_matchers - 1;
   }

  public:
   MatchCounts(
      CopyOnWriteContainer first_child_rows,
      size_t table_size,
      uint32_t number_of_matchers,
      size_t child_count,
      uint32_t chunk_size
   )
       : entries(table_size),
         number_of_matchers(static_cast<int>(number_of_matchers)),
         child_count(static_cast<int>(child_count)),
         chunk_size(chunk_size) {
      entries[0] = std::move(first_child_rows);
      markReached(0);
   }

   /// Adds the `i`-th child, which matches `child`
   void addChild(int i, const CopyOnWriteContainer& child) {
      if (child.empty()) {
         return;
      }
      for (int j = highestEntry(i); j > lowestEntry(i); --j) {
         if (!entries[j - 1].empty()) {
            addRows(j, entries[j - 1].view() & child.view());
         }
      }
      if (firstEntryMatters(i)) {
         entries[0] |= child.view();
         markReached(0);
      }
   }

   /// Adds the `i`-th child, which matches the rows that are not in `child`
   void addNegatedChild(int i, const CopyOnWriteContainer& child) {
      for (int j = highestEntry(i); j > lowestEntry(i); --j) {
         if (entries[j - 1].empty()) {
            continue;
         }
         if (child.empty()) {
            // The negated child matches every row of `entries[j - 1]`
            const CopyOnWriteContainer& previous = entries[j - 1];
            if (entries[j].empty()) {
               entries[j] = previous;
            } else {
               entries[j] |= previous.view();
            }
            markReached(j);
         } else {
            addRows(j, entries[j - 1].view() - child.view());
         }
      }
      if (firstEntryMatters(i)) {
         entries[0] |= RoaringContainerView{roaring_util::complement(child.view(), chunk_size)};
         markReached(0);
      }
   }
   // NOLINTEND(readability-identifier-length)

   /// The rows that at least `count` children match
   [[nodiscard]] CopyOnWriteContainer& atLeast(uint32_t count) { return entries[count - 1]; }
};

/// The number of children that match each row of one chunk, in binary: bit `b` of the counts of
/// the 64 rows of word `w` is `counts[w * bit_count + b]`. A child is added word by word, with a
/// ripple-carry addition that stops once the word's carry is zero, i.e. after about two bits on
/// average. Unlike `MatchCounts`, its cost does not grow with the number of matchers.
class BitSlicedCounts {
   uint32_t chunk_size;
   size_t word_count;
   size_t bit_count;
   std::vector<uint64_t> counts;
   std::vector<uint64_t> child_words;

  public:
   BitSlicedCounts(uint32_t chunk_size, size_t child_count)
       : chunk_size(chunk_size),
         word_count((chunk_size + 63) / 64),
         // Every count is at most `child_count`
         bit_count(std::bit_width(child_count)),
         counts(word_count * bit_count, 0),
         child_words(roaring_util::BITSET_CONTAINER_WORDS, 0) {}

   /// Adds a child that matches `rows` or, if `negated`, the rows that are not in `rows`
   void add(RoaringContainerView rows, bool negated) {
      std::fill_n(child_words.begin(), word_count, 0);
      roaring_util::orIntoBitset(
         rows,
         std::span<uint64_t, roaring_util::BITSET_CONTAINER_WORDS>{
            child_words.data(), roaring_util::BITSET_CONTAINER_WORDS
         }
      );
      const uint64_t flip = negated ? ~uint64_t{0} : 0;
      for (size_t word = 0; word < word_count; ++word) {
         uint64_t carry = child_words[word] ^ flip;
         uint64_t* word_counts = &counts[word * bit_count];
         // The bits past the chunk may be counted too, but they never exceed `child_count` either
         for (size_t bit = 0; carry != 0; ++bit) {
            const uint64_t next_carry = word_counts[bit] & carry;
            word_counts[bit] ^= carry;
            carry = next_carry;
         }
      }
   }

   /// The rows whose count is at least (or, if `match_exactly`, exactly) `count`
   [[nodiscard]] CopyOnWriteContainer select(uint32_t count, bool match_exactly) const {
      if (std::cmp_greater(std::bit_width(count), bit_count)) {
         // Every count is below 2^bit_count <= count
         return CopyOnWriteContainer{RoaringContainer::withCapacity(1)};
      }
      return CopyOnWriteContainer{RoaringContainer::bitsetFilledBy([&](auto words) {
         for (size_t word = 0; word < word_count; ++word) {
            // Compare the counts with `count` from the most significant bit on: `equal` holds the
            // rows whose bits so far equal those of `count`, `greater` those whose bits are greater
            uint64_t equal = ~uint64_t{0};
            uint64_t greater = 0;
            const uint64_t* word_counts = &counts[word * bit_count];
            for (size_t bit = bit_count; bit-- > 0;) {
               if (((count >> bit) & 1U) != 0) {
                  equal &= word_counts[bit];
               } else {
                  greater |= equal & word_counts[bit];
                  equal &= ~word_counts[bit];
               }
            }
            words[word] = match_exactly ? equal : (equal | greater);
         }
         if (chunk_size % 64 != 0) {
            words[word_count - 1] &= (uint64_t{1} << (chunk_size % 64)) - 1;
         }
      })};
   }
};

/// The width up to which `MatchCounts` is used: it updates up to this many entries per child,
/// while `BitSlicedCounts` adds every child to the counts word by word. Above this width, the
/// latter is faster on dense as well as on sparse children.
constexpr size_t MAX_MATCH_COUNTS_WIDTH = 8;

}  // namespace

roaring_util::CopyOnWriteContainer Threshold::evaluateChunk(uint16_t chunk_id) const {
   EVOBENCH_SCOPE("Threshold", "evaluateChunk");
   const uint32_t chunk_size = row_layout.chunkSize(chunk_id);
   // When matching exactly, we need to keep track of the ones that matched too many
   const size_t table_size = match_exactly ? number_of_matchers + 1 : number_of_matchers;
   const size_t child_count = non_negated_children.size() + negated_children.size();

   // `MatchCounts` updates the entries that are reached and can still affect the result, at most
   // `table_size` and `child_count - number_of_matchers + 1` many
   const size_t match_counts_width = std::min(table_size, child_count - number_of_matchers + 1);
   if (match_counts_width > MAX_MATCH_COUNTS_WIDTH) {
      BitSlicedCounts counts(chunk_size, child_count);
      for (const auto& child : non_negated_children) {
         counts.add(child->evaluateChunk(chunk_id).view(), /*negated=*/false);
      }
      for (const auto& child : negated_children) {
         counts.add(child->evaluateChunk(chunk_id).view(), /*negated=*/true);
      }
      return counts.select(number_of_matchers, match_exactly);
   }

   CopyOnWriteContainer first_child_rows;
   if (non_negated_children.empty()) {
      first_child_rows = CopyOnWriteContainer(
         roaring_util::complement(negated_children[0]->evaluateChunk(chunk_id).view(), chunk_size)
      );
   } else {
      first_child_rows = non_negated_children[0]->evaluateChunk(chunk_id);
   }
   MatchCounts counts(
      std::move(first_child_rows), table_size, number_of_matchers, child_count, chunk_size
   );

   const int non_negated_child_count = static_cast<int>(non_negated_children.size());
   for (int idx = 1; idx < non_negated_child_count; ++idx) {
      counts.addChild(idx, non_negated_children[idx]->evaluateChunk(chunk_id));
   }

   // Only now iterate over negated children.
   // We need to skip the first element, if it is already taken as start-point.
   // We change the operator from 'and' to 'and_not' for the propagation and update the 0th bitmap
   // with the inverse of the negated bitmap
   // We hope the case of flipping does not occur, as 'k - i' might always be '< n - 1'
   // (Number of children left is less than the distance we need to cross to reach the result)
   const int took_first_offset = non_negated_children.empty() ? 1 : 0;
   const int negated_child_count = static_cast<int>(negated_children.size());
   for (int local_idx = took_first_offset; local_idx < negated_child_count; ++local_idx) {
      counts.addNegatedChild(
         local_idx + non_negated_child_count, negated_children[local_idx]->evaluateChunk(chunk_id)
      );
   }

   if (match_exactly) {
      // Because exact, we remove all that have too many
      counts.atLeast(number_of_matchers) -= counts.atLeast(number_of_matchers + 1).view();
   }
   return std::move(counts.atLeast(number_of_matchers));
}

std::unique_ptr<Operator> Threshold::negate(std::unique_ptr<Threshold>&& threshold) {
   auto row_layout = threshold->row_layout;
   return std::make_unique<Complement>(std::move(threshold), std::move(row_layout));
}

}  // namespace rhydb::query_engine::filter::operators
