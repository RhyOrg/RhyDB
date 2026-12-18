#include "rhydb/query_engine/scalar_expressions/arithmetic.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <fmt/format.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/illegal_query_exception.h"

namespace rhydb::query_engine::scalar_expressions {

namespace {

/// The checked variant of the Arrow function fails the execution on an integer overflow instead of
/// wrapping around
const char* arrowFunctionName(Arithmetic::Operation operation) {
   // A switch makes the compiler flag every operation added later that is missing here
   // NOLINTNEXTLINE(readability-trivial-switch)
   switch (operation) {
      case Arithmetic::Operation::ADD:
         return "add_checked";
   }
   RHYDB_UNREACHABLE();
}

}  // namespace

std::string_view Arithmetic::operationSymbol(Operation operation) {
   // NOLINTNEXTLINE(readability-trivial-switch)
   switch (operation) {
      case Operation::ADD:
         return "+";
   }
   RHYDB_UNREACHABLE();
}

bool Arithmetic::isNumeric(const schema::DataTypePtr& type) {
   const auto plain_type = type->getPlainType();
   return plain_type == schema::DataType::INT32 || plain_type == schema::DataType::INT64 ||
          plain_type == schema::DataType::FLOAT;
}

Arithmetic::Arithmetic(
   Operation operation,
   std::unique_ptr<ScalarExpression> left,
   std::unique_ptr<ScalarExpression> right
)
    : operation(operation),
      left(std::move(left)),
      right(std::move(right)) {
   RHYDB_ASSERT(this->left != nullptr);
   RHYDB_ASSERT(this->right != nullptr);
   RHYDB_ASSERT(isNumeric(this->left->type()));
   RHYDB_ASSERT(this->left->type()->getPlainType() == this->right->type()->getPlainType());
}

schema::DataTypePtr Arithmetic::type() const {
   return left->type()->getPlainType();
}

std::string Arithmetic::toString() const {
   return fmt::format(
      "({} {} {})", left->toString(), operationSymbol(operation), right->toString()
   );
}

std::vector<schema::ColumnIdentifier> Arithmetic::freeIUs() const {
   std::vector<schema::ColumnIdentifier> result = left->freeIUs();
   std::ranges::move(right->freeIUs(), std::back_inserter(result));
   return result;
}

arrow::Result<arrow::compute::Expression> Arithmetic::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto left_expression, left->toArrowExpression());
   ARROW_ASSIGN_OR_RAISE(auto right_expression, right->toArrowExpression());
   return arrow::compute::call(
      arrowFunctionName(operation), {std::move(left_expression), std::move(right_expression)}
   );
}

std::unique_ptr<ScalarExpression> Arithmetic::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   return std::make_unique<Arithmetic>(
      operation, left->rewrite(table, mode), right->rewrite(table, mode)
   );
}

std::unique_ptr<filter::operators::Operator> Arithmetic::compile(
   const storage::Table& /*table*/,
   bool /*with_null_rows*/
) const {
   throw IllegalQueryException(
      "An arithmetic expression such as '{}' cannot be evaluated in a filter on a table scan. "
      "Compute the value with map() first, e.g. data.map({{x := a {} 1}}).filter(x > 3)",
      toString(),
      operationSymbol(operation)
   );
}

}  // namespace rhydb::query_engine::scalar_expressions
