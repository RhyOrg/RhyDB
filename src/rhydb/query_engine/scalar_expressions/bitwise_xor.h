#pragma once

#include <cstddef>
#include <memory>
#include <string>
#include <vector>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// A scalar expression that evaluates to the bitwise "exclusive or" of the integers its two child
/// expressions evaluate to. Both children must have the same type, an int32 or an int64, which is
/// also the type of the result. The result is null where either child is null.
class BitwiseXor : public ScalarExpression {
  public:
   std::unique_ptr<ScalarExpression> left;
   std::unique_ptr<ScalarExpression> right;

   BitwiseXor(std::unique_ptr<ScalarExpression> left, std::unique_ptr<ScalarExpression> right);

   [[nodiscard]] schema::DataTypePtr type() const override;

   static constexpr Kind KIND = Kind::BITWISE_XOR;
   [[nodiscard]] Kind kind() const override { return KIND; }

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override;

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<BitwiseXor>(left->clone(), right->clone());
   }

   [[nodiscard]] size_t nodeCount() const override {
      return 1 + left->nodeCount() + right->nodeCount();
   }

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

}  // namespace rhydb::query_engine::scalar_expressions
