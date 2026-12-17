#pragma once

#include <memory>
#include <string>
#include <vector>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// A scalar expression that evaluates to its left child expression, or to its right child
/// expression where the left one is null. Both children have the same plain type, which is also
/// the type of this expression.
class Coalesce : public ScalarExpression {
  public:
   std::unique_ptr<ScalarExpression> left;
   std::unique_ptr<ScalarExpression> right;

   Coalesce(std::unique_ptr<ScalarExpression> left, std::unique_ptr<ScalarExpression> right);

   [[nodiscard]] schema::DataTypePtr type() const override { return left->type()->getPlainType(); }

   static constexpr Kind KIND = Kind::COALESCE;
   [[nodiscard]] Kind kind() const override { return KIND; }
   [[nodiscard]] size_t nodeCount() const override {
      return 1 + left->nodeCount() + right->nodeCount();
   }

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override;

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<Coalesce>(left->clone(), right->clone());
   }

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

}  // namespace rhydb::query_engine::scalar_expressions
