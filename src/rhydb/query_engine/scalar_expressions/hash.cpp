#include "rhydb/query_engine/scalar_expressions/hash.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <fmt/format.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/exec_node/hash_expression.h"
#include "rhydb/query_engine/filter/operators/operator.h"

namespace rhydb::query_engine::scalar_expressions {

Hash::Hash(std::unique_ptr<ScalarExpression> input)
    : input(std::move(input)) {
   RHYDB_ASSERT(this->input != nullptr);
}

std::string Hash::toString() const {
   return fmt::format("hash({})", input->toString());
}

std::vector<schema::ColumnIdentifier> Hash::freeIUs() const {
   return input->freeIUs();
}

arrow::Result<arrow::compute::Expression> Hash::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto input_expression, input->toArrowExpression());
   // Hash the same number to the same value, whatever the width of the input
   if (input->type()->getPlainType() == schema::DataType::INT32) {
      input_expression = arrow::compute::call(
         "cast", {std::move(input_expression)}, arrow::compute::CastOptions::Safe(arrow::int64())
      );
   }
   return exec_node::HashExpression::make(std::move(input_expression));
}

std::unique_ptr<ScalarExpression> Hash::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   return std::make_unique<Hash>(input->rewrite(table, mode));
}

std::unique_ptr<filter::operators::Operator> Hash::
   compile(const storage::Table& /*table*/, bool /*with_null_rows*/) const {
   RHYDB_UNIMPLEMENTED();
}

}  // namespace rhydb::query_engine::scalar_expressions
