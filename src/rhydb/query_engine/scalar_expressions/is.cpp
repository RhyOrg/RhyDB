#include "rhydb/query_engine/scalar_expressions/is.h"

#include <algorithm>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <fmt/format.h>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/scalar_expressions/and.h"
#include "rhydb/query_engine/scalar_expressions/comparison.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/is_null.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/query_engine/scalar_expressions/negation.h"

namespace rhydb::query_engine::scalar_expressions {

Is::Is(std::unique_ptr<ScalarExpression> left, std::unique_ptr<ScalarExpression> right)
    : left(std::move(left)),
      right(std::move(right)) {
   checkTimestampComparable(*this->left, *this->right);
}

std::string Is::toString() const {
   return fmt::format("{} IS {}", left->toString(), right->toString());
}

std::vector<schema::ColumnIdentifier> Is::freeIUs() const {
   std::vector<schema::ColumnIdentifier> result = left->freeIUs();
   std::ranges::move(right->freeIUs(), std::back_inserter(result));
   return result;
}

arrow::Result<arrow::compute::Expression> Is::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto left_expression, left->toArrowExpression());
   ARROW_ASSIGN_OR_RAISE(auto right_expression, right->toArrowExpression());
   if (isA<NullLiteral>(right.get())) {
      return arrow::compute::is_null(left_expression);
   }
   if (isA<NullLiteral>(left.get())) {
      return arrow::compute::is_null(right_expression);
   }
   // `=` is null exactly when a side is null, and then the result is whether both sides are null
   return arrow::compute::call(
      "coalesce",
      {
         arrow::compute::equal(left_expression, right_expression),
         arrow::compute::and_(
            arrow::compute::is_null(left_expression), arrow::compute::is_null(right_expression)
         ),
      }
   );
}

std::unique_ptr<ScalarExpression> Is::lower() const {
   const auto* left_field = dynCast<FieldRef>(left.get());
   const auto* right_field = dynCast<FieldRef>(right.get());
   if ((left_field == nullptr) == (right_field == nullptr)) {
      return nullptr;
   }
   const auto& column = left_field != nullptr ? left_field->column : right_field->column;
   const ScalarExpression& value = left_field != nullptr ? *right : *left;

   if (isA<NullLiteral>(&value)) {
      return std::make_unique<IsNull>(column);
   }
   // `column = value` is null exactly on the null rows of `column`, where `is` is false
   ScalarExpressionVector children;
   children.push_back(
      std::make_unique<Comparison>(
         left->clone(), right->clone(), filter::operators::Comparator::EQUALS
      )
   );
   children.push_back(std::make_unique<Negation>(std::make_unique<IsNull>(column)));
   return std::make_unique<And>(std::move(children));
}

std::unique_ptr<ScalarExpression> Is::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   if (auto lowered = lower()) {
      return lowered->rewrite(table, mode);
   }
   return clone();
}

std::unique_ptr<filter::operators::Operator> Is::compile(
   const storage::Table& table,
   bool with_null_rows
) const {
   auto lowered = lower();
   CHECK_RHYDB_QUERY(
      lowered != nullptr,
      "An is() expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value"
   );
   return lowered->compile(table, with_null_rows);
}

}  // namespace rhydb::query_engine::scalar_expressions
