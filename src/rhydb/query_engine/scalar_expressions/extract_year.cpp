#include "rhydb/query_engine/scalar_expressions/extract_year.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <arrow/type.h>
#include <fmt/format.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/operator.h"

namespace rhydb::query_engine::scalar_expressions {

ExtractYear::ExtractYear(std::unique_ptr<ScalarExpression> input)
    : input(std::move(input)) {
   RHYDB_ASSERT(this->input != nullptr);
}

std::string ExtractYear::toString() const {
   return fmt::format("{}.extractYear()", input->toString());
}

std::vector<schema::ColumnIdentifier> ExtractYear::freeIUs() const {
   return input->freeIUs();
}

arrow::Result<arrow::compute::Expression> ExtractYear::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto input_expression, input->toArrowExpression());
   return arrow::compute::call(
      "cast",
      {arrow::compute::call("year", {input_expression})},
      arrow::compute::CastOptions::Safe(arrow::int32())
   );
}

std::unique_ptr<ScalarExpression> ExtractYear::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   return std::make_unique<ExtractYear>(input->rewrite(table, mode));
}

std::unique_ptr<filter::operators::Operator> ExtractYear::
   compile(const storage::Table& /*table*/, bool /*with_null_rows*/) const {
   RHYDB_UNIMPLEMENTED();
}

}  // namespace rhydb::query_engine::scalar_expressions
