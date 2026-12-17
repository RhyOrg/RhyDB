#include "rhydb/query_engine/scalar_expressions/coalesce.h"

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

Coalesce::Coalesce(std::unique_ptr<ScalarExpression> left, std::unique_ptr<ScalarExpression> right)
    : left(std::move(left)),
      right(std::move(right)) {
   RHYDB_ASSERT(this->left != nullptr);
   RHYDB_ASSERT(this->right != nullptr);
   RHYDB_ASSERT(this->left->type()->getPlainType() == this->right->type()->getPlainType());
}

std::string Coalesce::toString() const {
   return fmt::format("coalesce({}, {})", left->toString(), right->toString());
}

std::vector<schema::ColumnIdentifier> Coalesce::freeIUs() const {
   std::vector<schema::ColumnIdentifier> result = left->freeIUs();
   std::ranges::move(right->freeIUs(), std::back_inserter(result));
   return result;
}

arrow::Result<arrow::compute::Expression> Coalesce::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto left_expression, left->toArrowExpression());
   ARROW_ASSIGN_OR_RAISE(auto right_expression, right->toArrowExpression());
   return arrow::compute::call(
      "coalesce", {std::move(left_expression), std::move(right_expression)}
   );
}

std::unique_ptr<ScalarExpression> Coalesce::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   return std::make_unique<Coalesce>(left->rewrite(table, mode), right->rewrite(table, mode));
}

std::unique_ptr<filter::operators::Operator> Coalesce::compile(
   const storage::Table& /*table*/,
   bool /*with_null_rows*/
) const {
   throw IllegalQueryException(
      "A coalesce() cannot be evaluated in a filter on a table scan. Compute the value with map() "
      "first, e.g. data.map({x := a.coalesce(0)}).filter(x > 3)"
   );
}

}  // namespace rhydb::query_engine::scalar_expressions
