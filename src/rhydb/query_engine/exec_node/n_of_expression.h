#pragma once

#include <cstdint>
#include <vector>

#include <arrow/compute/expression.h>

namespace rhydb::query_engine::exec_node {

/// Whether at least or exactly `number_of_matchers` of the boolean `children` are true, in
/// three-valued logic: null where the children that are null decide it. Each child is an argument
/// of a single call, so it is evaluated once, and nesting stays linear in size.
class NOfExpression {
  public:
   static arrow::compute::Expression make(
      std::vector<arrow::compute::Expression> children,
      int64_t number_of_matchers,
      bool match_exactly
   );
};

}  // namespace rhydb::query_engine::exec_node
