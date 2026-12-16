#include "rhydb/query_engine/exec_node/hash_expression.h"

#include <algorithm>
#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <utility>

#include <arrow/api.h>
#include <arrow/compute/api.h>
#include <arrow/compute/expression.h>
#include <arrow/compute/kernel.h>
#include <arrow/compute/registry.h>
#include <fmt/format.h>

#include "rhydb/common/murmur_hash.h"

namespace rhydb::query_engine::exec_node {

namespace {

int64_t hashValue(int64_t value) {
   return static_cast<int64_t>(common::murmur64(static_cast<uint64_t>(value)));
}

arrow::Status hashKernel(
   arrow::compute::KernelContext* /*context*/,
   const arrow::compute::ExecSpan& input,
   arrow::compute::ExecResult* out
) {
   if (input.num_values() != 1) {
      return arrow::Status::Invalid("Expected 1 input, got ", input.num_values());
   }
   // The output is preallocated and its validity is the input's validity. Only values are written.
   int64_t* output = out->array_span_mutable()->GetValues<int64_t>(1);
   const arrow::compute::ExecValue& value = input.values[0];
   if (value.is_scalar()) {
      const auto& scalar = static_cast<const arrow::Int64Scalar&>(*value.scalar);
      std::fill_n(output, input.length, hashValue(scalar.value));
      return arrow::Status::OK();
   }
   const int64_t* values = value.array.GetValues<int64_t>(1);
   for (int64_t index = 0; index < input.length; ++index) {
      output[index] = hashValue(values[index]);
   }
   return arrow::Status::OK();
}

std::string registerHashFunction() {
   const std::string function_name = "rhydb_hash";
   const std::string summary = "Hashes an int64 with the MurmurHash3 64-bit finalizer";
   auto function = std::make_shared<arrow::compute::ScalarFunction>(
      function_name,
      arrow::compute::Arity::Unary(),
      arrow::compute::FunctionDoc(summary, summary, {"value"})
   );

   arrow::compute::ScalarKernel kernel;
   kernel.exec = hashKernel;
   kernel.signature = arrow::compute::KernelSignature::Make({arrow::int64()}, arrow::int64());

   auto status = function->AddKernel(std::move(kernel));
   if (status.ok()) {
      status = arrow::compute::GetFunctionRegistry()->AddFunction(std::move(function));
   }
   if (!status.ok()) {
      throw std::runtime_error(fmt::format("Err: {}", status.ToString()));
   }
   return function_name;
}

}  // namespace

arrow::compute::Expression HashExpression::make(arrow::compute::Expression input_expression) {
   static const std::string function_name = registerHashFunction();
   return arrow::compute::call(function_name, {std::move(input_expression)});
}

}  // namespace rhydb::query_engine::exec_node
