#pragma once

#include <memory>
#include <string>
#include <vector>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// Null-safe equality `left.is(right)` (SQL `IS NOT DISTINCT FROM`). Like `left = right`, except
/// that it never evaluates to null: two nulls are equal, and a null is not equal to a non-null
/// value. So `!(column.is('a'))` selects the rows where `column` is null, unlike `!(column = 'a')`.
///
/// Like Comparison, it is compiled to a filter only when one side is a column reference and the
/// other a literal value (`column.is(null)` is `column.isNull()`). Every other shape is only
/// evaluated by Arrow.
class Is : public ScalarExpression {
   std::unique_ptr<ScalarExpression> left;
   std::unique_ptr<ScalarExpression> right;

   /// The equivalent expression built from Comparison and IsNull, or nullptr if this shape
   /// cannot be compiled to a filter.
   [[nodiscard]] std::unique_ptr<ScalarExpression> lower() const;

  public:
   Is(std::unique_ptr<ScalarExpression> left, std::unique_ptr<ScalarExpression> right);

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<Is>(left->clone(), right->clone());
   }

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] size_t nodeCount() const override {
      return 1 + left->nodeCount() + right->nodeCount();
   }
   static constexpr Kind KIND = Kind::IS;
   [[nodiscard]] Kind kind() const override { return KIND; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override;

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

}  // namespace rhydb::query_engine::scalar_expressions
