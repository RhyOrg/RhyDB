#pragma once

#include <cstddef>
#include <string_view>

#include "rhydb/query_engine/illegal_query_exception.h"

namespace rhydb::query_engine::scalar_expressions {

/// Arrow evaluates `or`, `and` and the sums of `nOf` as chains that are as deep as they have
/// operands, and walks them recursively, so a few thousand operands overflow the stack. Expressions
/// that Arrow evaluates may therefore have at most this many operands. Filters directly on a table
/// are evaluated with bitmaps instead and are not limited.
constexpr size_t MAX_ARROW_EXPRESSION_OPERANDS = 1'000;

inline void checkArrowOperandCount(size_t operand_count, std::string_view expression_name) {
   CHECK_RHYDB_QUERY(
      operand_count <= MAX_ARROW_EXPRESSION_OPERANDS,
      "{} has {} operands, but at most {} are supported where it is not applied directly to a "
      "table, e.g. in a filter after limit or group, or in map",
      expression_name,
      operand_count,
      MAX_ARROW_EXPRESSION_OPERANDS
   )
}

}  // namespace rhydb::query_engine::scalar_expressions
