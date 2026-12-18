#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// A scalar expression that evaluates to the result of an arithmetic operation on the numbers its
/// two child expressions evaluate to. Both children must have the same type, an int32, an int64 or
/// a float, which is also the type of the result. The result is null where either child is null.
/// An overflow of an integer operation fails the execution.
class Arithmetic : public ScalarExpression {
  public:
   enum class Operation : uint8_t {
      ADD,
   };

   /// The operator in SaneQL, e.g. `+`
   [[nodiscard]] static std::string_view operationSymbol(Operation operation);

   /// Whether an arithmetic operation is defined on values of `type`
   [[nodiscard]] static bool isNumeric(const schema::DataTypePtr& type);

   Operation operation;
   std::unique_ptr<ScalarExpression> left;
   std::unique_ptr<ScalarExpression> right;

   Arithmetic(
      Operation operation,
      std::unique_ptr<ScalarExpression> left,
      std::unique_ptr<ScalarExpression> right
   );

   [[nodiscard]] schema::DataTypePtr type() const override;

   static constexpr Kind KIND = Kind::ARITHMETIC;
   [[nodiscard]] Kind kind() const override { return KIND; }

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override;

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<Arithmetic>(operation, left->clone(), right->clone());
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
