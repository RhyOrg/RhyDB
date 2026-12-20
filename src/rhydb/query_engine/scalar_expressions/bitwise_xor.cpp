#include "rhydb/query_engine/scalar_expressions/bitwise_xor.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <fmt/format.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/illegal_query_exception.h"

namespace rhydb::query_engine::scalar_expressions {

namespace {

bool isInteger(const schema::DataTypePtr& type) {
   const auto plain_type = type->getPlainType();
   return plain_type == schema::DataType::INT32 || plain_type == schema::DataType::INT64;
}

}  // namespace

BitwiseXor::BitwiseXor(
   std::unique_ptr<ScalarExpression> left,
   std::unique_ptr<ScalarExpression> right
)
    : left(std::move(left)),
      right(std::move(right)) {
   RHYDB_ASSERT(this->left != nullptr);
   RHYDB_ASSERT(this->right != nullptr);
   RHYDB_ASSERT(isInteger(this->left->type()));
   RHYDB_ASSERT(this->left->type()->getPlainType() == this->right->type()->getPlainType());
}

schema::DataTypePtr BitwiseXor::type() const {
   return left->type()->getPlainType();
}

std::string BitwiseXor::toString() const {
   return fmt::format("bitwiseXor({}, {})", left->toString(), right->toString());
}

std::vector<schema::ColumnIdentifier> BitwiseXor::freeIUs() const {
   std::vector<schema::ColumnIdentifier> result = left->freeIUs();
   std::ranges::move(right->freeIUs(), std::back_inserter(result));
   return result;
}

arrow::Result<arrow::compute::Expression> BitwiseXor::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto left_expression, left->toArrowExpression());
   ARROW_ASSIGN_OR_RAISE(auto right_expression, right->toArrowExpression());
   return arrow::compute::call(
      "bit_wise_xor", {std::move(left_expression), std::move(right_expression)}
   );
}

std::unique_ptr<ScalarExpression> BitwiseXor::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   return std::make_unique<BitwiseXor>(left->rewrite(table, mode), right->rewrite(table, mode));
}

std::unique_ptr<filter::operators::Operator> BitwiseXor::compile(
   const storage::Table& /*table*/,
   bool /*with_null_rows*/
) const {
   throw IllegalQueryException(
      "A bitwiseXor() cannot be evaluated in a filter on a table scan. Compute the value with "
      "map() first, e.g. data.map({x := a.bitwiseXor(1)}).filter(x > 3)"
   );
}

}  // namespace rhydb::query_engine::scalar_expressions
