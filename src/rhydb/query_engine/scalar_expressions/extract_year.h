#pragma once

#include <memory>
#include <string>
#include <vector>

#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

/// A scalar expression that evaluates to the calendar year of the date its child expression
/// evaluates to, as an int32, e.g. `2021` for `2021-03-21`. The year of null is null.
class ExtractYear : public ScalarExpression {
  public:
   std::unique_ptr<ScalarExpression> input;

   explicit ExtractYear(std::unique_ptr<ScalarExpression> input);

   [[nodiscard]] schema::DataTypePtr type() const override { return schema::DataType::INT32; }

   static constexpr Kind KIND = Kind::EXTRACT_YEAR;
   [[nodiscard]] Kind kind() const override { return KIND; }

   [[nodiscard]] std::string toString() const override;

   [[nodiscard]] size_t nodeCount() const override { return 1 + input->nodeCount(); }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> freeIUs() const override;

   [[nodiscard]] arrow::Result<arrow::compute::Expression> toArrowExpression() const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> rewrite(
      const storage::Table& table,
      AmbiguityMode mode
   ) const override;

   [[nodiscard]] std::unique_ptr<ScalarExpression> clone() const override {
      return std::make_unique<ExtractYear>(input->clone());
   }

   [[nodiscard]] std::unique_ptr<filter::operators::Operator> compile(
      const storage::Table& table,
      bool with_null_rows
   ) const override;
};

}  // namespace rhydb::query_engine::scalar_expressions
