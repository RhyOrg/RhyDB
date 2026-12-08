#include "rhydb/query_engine/filter/operators/range_selection.h"

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <boost/algorithm/string/join.hpp>

#include "evobench/evobench.hpp"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/complement.h"
#include "rhydb/query_engine/filter/operators/operator.h"

namespace rhydb::query_engine::filter::operators {

using storage::column::RowId;

// NOLINTNEXTLINE(bugprone-easily-swappable-parameters)
RangeSelection::Range::Range(RowId start, RowId end)
    : start(start),
      end(end) {}

RangeSelection::RangeSelection(std::vector<Range>&& ranges, storage::column::RowLayout row_layout)
    : Operator(std::move(row_layout)),
      ranges(std::move(ranges)) {
   const auto is_valid_position = [this](RowId row_id) {
      return (row_id.chunk_id < this->row_layout.numChunks() &&
              row_id.row_in_chunk < this->row_layout.chunkSize(row_id.chunk_id)) ||
             (row_id.chunk_id == this->row_layout.numChunks() && row_id.row_in_chunk == 0);
   };
   for (const auto& range : this->ranges) {
      RHYDB_ASSERT(is_valid_position(range.start));
      RHYDB_ASSERT(is_valid_position(range.end));
   }

   // The ranges may come in any order and overlap. They are sorted, merged and stripped of empty
   // ones, so evaluating a chunk only looks at the ranges that reach into it.
   std::erase_if(this->ranges, [](const Range& range) {
      return range.start.toGlobal() >= range.end.toGlobal();
   });
   std::ranges::sort(this->ranges, {}, [](const Range& range) { return range.start.toGlobal(); });
   std::vector<Range> merged;
   for (const auto& range : this->ranges) {
      if (!merged.empty() && range.start.toGlobal() <= merged.back().end.toGlobal()) {
         if (range.end.toGlobal() > merged.back().end.toGlobal()) {
            merged.back().end = range.end;
         }
      } else {
         merged.push_back(range);
      }
   }
   this->ranges = std::move(merged);
}

RangeSelection::~RangeSelection() noexcept = default;

std::string RangeSelection::toString() const {
   std::vector<std::string> range_strings;
   std::ranges::transform(
      ranges, std::back_inserter(range_strings), [](const RangeSelection::Range& range) {
         return fmt::format(
            "({},{})-({},{})",
            range.start.chunk_id,
            range.start.row_in_chunk,
            range.end.chunk_id,
            range.end.row_in_chunk
         );
      }
   );
   return "RangeSelection(" + boost::algorithm::join(range_strings, ", ") + ")";
}

Type RangeSelection::type() const {
   return RANGE_SELECTION;
}

roaring_util::CopyOnWriteContainer RangeSelection::evaluateChunk(uint16_t chunk_id) const {
   EVOBENCH_SCOPE("RangeSelection", "evaluateChunk");
   // The global row ids of the chunk's rows. A range spanning several chunks also spans the unused
   // row ids between them, which this intersection drops.
   const uint32_t chunk_start = RowId::chunkStart(chunk_id);
   const uint32_t chunk_end = chunk_start + row_layout.chunkSize(chunk_id);
   // The ranges are sorted and disjoint, so their ends are sorted too
   const auto first_range = std::ranges::partition_point(ranges, [&](const Range& range) {
      return range.end.toGlobal() <= chunk_start;
   });
   roaring_util::CopyOnWriteContainer result;
   for (auto range = first_range; range != ranges.end() && range->start.toGlobal() < chunk_end;
        ++range) {
      const uint32_t range_start = std::max(range->start.toGlobal(), chunk_start);
      const uint32_t range_end = std::min(range->end.toGlobal(), chunk_end);
      if (range_start < range_end) {
         result |= roaring_util::RoaringContainerView{roaring_util::RoaringContainer::ofRange(
            range_start - chunk_start, range_end - chunk_start
         )};
      }
   }
   return result;
}

std::unique_ptr<Operator> RangeSelection::negate(
   std::unique_ptr<RangeSelection>&& range_selection
) {
   std::vector<Range> new_ranges;
   // Guard against empty case
   if (range_selection->row_layout.numChunks() == 0) {
      return std::make_unique<RangeSelection>(
         std::move(new_ranges), std::move(range_selection->row_layout)
      );
   }
   RowId last_end = *range_selection->row_layout.begin();
   for (const auto& current : range_selection->ranges) {
      if (last_end != current.start) {
         new_ranges.emplace_back(last_end, current.start);
      }
      last_end = current.end;
   }
   const RowId ranges_end{
      .chunk_id = static_cast<uint16_t>(range_selection->row_layout.numChunks()),
      .row_in_chunk = 0,
   };
   if (last_end != ranges_end) {
      new_ranges.emplace_back(last_end, ranges_end);
   }
   return std::make_unique<RangeSelection>(
      std::move(new_ranges), std::move(range_selection->row_layout)
   );
}

}  // namespace rhydb::query_engine::filter::operators
