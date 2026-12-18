#pragma once

#include <arrow/compute/expression.h>

namespace rhydb::query_engine::exec_node {

/// Hashes an `int64` expression to an `int64` expression, which holds the bits of
/// `common::murmur64` of the input. Null stays null.
class HashExpression {
  public:
   static arrow::compute::Expression make(arrow::compute::Expression input_expression);
};

}  // namespace rhydb::query_engine::exec_node
