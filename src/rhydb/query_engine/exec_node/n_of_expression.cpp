#include "rhydb/query_engine/exec_node/n_of_expression.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

#include <arrow/api.h>
#include <arrow/compute/api.h>
#include <arrow/compute/expression.h>
#include <arrow/compute/kernel.h>
#include <arrow/compute/registry.h>
#include <arrow/util/bitmap_ops.h>
#include <fmt/format.h>

#include "rhydb/roaring_util/value_counts.h"

namespace rhydb::query_engine::exec_node {

namespace {

using roaring_util::BITSET_CONTAINER_WORDS;
using roaring_util::CONTAINER_VALUES;
using roaring_util::CountComparison;
using roaring_util::ValueCounts;

/// The bits of up to `CONTAINER_VALUES` rows, laid out like a bitset container
class Bits {
   std::vector<uint64_t> words = std::vector<uint64_t>(BITSET_CONTAINER_WORDS);

  public:
   std::span<uint64_t, BITSET_CONTAINER_WORDS> span() {
      return std::span<uint64_t, BITSET_CONTAINER_WORDS>{words.data(), BITSET_CONTAINER_WORDS};
   }

   uint64_t& operator[](size_t word) { return words[word]; }

   uint8_t* bytes() { return reinterpret_cast<uint8_t*>(words.data()); }

   /// Overwrites the first `length` bits with those of `bitmap` from bit `offset` on
   void copyFrom(const uint8_t* bitmap, int64_t offset, int64_t length) {
      arrow::internal::CopyBitmap(bitmap, offset, length, bytes(), 0);
   }

   /// Writes the first `length` bits into `bitmap` from bit `offset` on
   void copyTo(uint8_t* bitmap, int64_t offset, int64_t length) {
      arrow::internal::CopyBitmap(bytes(), 0, length, bitmap, offset);
   }
};

/// The children of a batch: the arrays, which are counted per row, and the number of scalar
/// children that are true or null, which are the same for every row
struct Children {
   std::vector<const arrow::ArraySpan*> arrays;
   bool arrays_have_nulls = false;
   int64_t true_scalars = 0;
   int64_t null_scalars = 0;
};

/// Evaluates the rows `[start, start + length)`, at most `CONTAINER_VALUES` many, into `output`.
///
/// Counts per row the children that are certainly true (true) and possibly true (true or null). At
/// least n children are true where at least n are certainly true, false where fewer than n are
/// possibly true, and null otherwise. Exactly n is `atLeast(n) && !atLeast(n + 1)`.
template <typename Count>
void evaluateRows(
   const Children& children,
   int64_t number_of_matchers,
   bool match_exactly,
   int64_t start,
   int64_t length,
   arrow::ArraySpan& output
) {
   ValueCounts<Count> certainly_true_counts{0};
   // Without null children, the children that are possibly true are those that are certainly true
   std::optional<ValueCounts<Count>> possibly_true_counts;
   if (children.arrays_have_nulls) {
      possibly_true_counts.emplace(0);
   }
   const size_t word_count = (static_cast<size_t>(length) + 63) / 64;

   Bits values;
   Bits validity;
   for (const auto* array : children.arrays) {
      values.copyFrom(array->buffers[1].data, array->offset + start, length);
      if (array->MayHaveNulls()) {
         validity.copyFrom(array->buffers[0].data, array->offset + start, length);
         // A null child is possibly true, whatever its value bit is
         for (size_t word = 0; word < word_count; ++word) {
            const uint64_t value_bits = values[word];
            values[word] = value_bits & validity[word];
            validity[word] = value_bits | ~validity[word];
         }
         certainly_true_counts.addBits(values.span());
         possibly_true_counts->addBits(validity.span());
         continue;
      }
      certainly_true_counts.addBits(values.span());
      if (possibly_true_counts.has_value()) {
         possibly_true_counts->addBits(values.span());
      }
   }
   const auto& possibly_true =
      possibly_true_counts.has_value() ? *possibly_true_counts : certainly_true_counts;

   // The rows where at least `required` children are certainly or possibly true. The scalar
   // children count towards every row, the counters only count the arrays.
   const auto universe_size = static_cast<uint32_t>(length);
   const auto max_count = static_cast<int64_t>(children.arrays.size()) + 1;
   const auto select_at_least =
      [&](
         const ValueCounts<Count>& counts, int64_t required, int64_t scalars_counted, Bits& selected
      ) {
         const auto count =
            static_cast<Count>(std::clamp<int64_t>(required - scalars_counted, 0, max_count));
         counts.selectBits(count, CountComparison::AT_LEAST, universe_size, selected.span());
      };
   const int64_t certainly_true_scalars = children.true_scalars;
   const int64_t possibly_true_scalars = children.true_scalars + children.null_scalars;

   Bits at_least_certainly;
   Bits at_least_possibly;
   select_at_least(
      certainly_true_counts, number_of_matchers, certainly_true_scalars, at_least_certainly
   );
   select_at_least(possibly_true, number_of_matchers, possibly_true_scalars, at_least_possibly);
   // `is_true` and `is_valid` reuse `values` and `validity`
   Bits& is_true = values;
   Bits& is_valid = validity;
   if (!match_exactly) {
      for (size_t word = 0; word < word_count; ++word) {
         is_true[word] = at_least_certainly[word];
         is_valid[word] = at_least_certainly[word] | ~at_least_possibly[word];
      }
   } else {
      Bits more_certainly;
      Bits more_possibly;
      select_at_least(
         certainly_true_counts, number_of_matchers + 1, certainly_true_scalars, more_certainly
      );
      select_at_least(possibly_true, number_of_matchers + 1, possibly_true_scalars, more_possibly);
      for (size_t word = 0; word < word_count; ++word) {
         is_true[word] = at_least_certainly[word] & ~more_possibly[word];
         const uint64_t is_false = ~at_least_possibly[word] | more_certainly[word];
         is_valid[word] = is_true[word] | is_false;
      }
   }
   is_true.copyTo(output.buffers[1].data, output.offset + start, length);
   is_valid.copyTo(output.buffers[0].data, output.offset + start, length);
}

arrow::Result<int64_t> numberOfMatchers(const arrow::compute::ExecValue& value) {
   // Arrow passes scalars as arrays of length 1 when every argument is a scalar
   if (value.is_scalar()) {
      const auto& scalar = static_cast<const arrow::Int64Scalar&>(*value.scalar);
      if (scalar.is_valid) {
         return scalar.value;
      }
   } else if (value.array.length > 0 && value.array.IsValid(0)) {
      return value.array.GetValues<int64_t>(1)[0];
   }
   return arrow::Status::Invalid("The number of matchers of n-of must not be null");
}

template <bool MatchExactly>
arrow::Status nOfKernel(
   arrow::compute::KernelContext* /*context*/,
   const arrow::compute::ExecSpan& input,
   arrow::compute::ExecResult* out
) {
   if (input.num_values() < 1) {
      return arrow::Status::Invalid("Expected at least 1 input, got ", input.num_values());
   }
   ARROW_ASSIGN_OR_RAISE(const int64_t requested_matchers, numberOfMatchers(input.values[0]));
   // Thresholds below 0 select the same rows as -1 and those above the number of children the same
   // as one more than it. Clamping them keeps `n + 1` and `n - scalars` from overflowing.
   const auto child_count = static_cast<int64_t>(input.values.size()) - 1;
   const int64_t number_of_matchers = std::clamp<int64_t>(requested_matchers, -1, child_count + 1);
   Children children;
   for (size_t index = 1; index < input.values.size(); ++index) {
      const arrow::compute::ExecValue& value = input.values[index];
      if (value.is_scalar()) {
         const auto& scalar = static_cast<const arrow::BooleanScalar&>(*value.scalar);
         if (!scalar.is_valid) {
            ++children.null_scalars;
         } else if (scalar.value) {
            ++children.true_scalars;
         }
         continue;
      }
      children.arrays.push_back(&value.array);
      children.arrays_have_nulls = children.arrays_have_nulls || value.array.MayHaveNulls();
   }

   // The output is preallocated, its values and validity are written here
   arrow::ArraySpan& output = *out->array_span_mutable();
   output.null_count = arrow::kUnknownNullCount;
   const auto row_count = static_cast<int64_t>(CONTAINER_VALUES);
   for (int64_t start = 0; start < input.length; start += row_count) {
      const int64_t length = std::min(row_count, input.length - start);
      if (children.arrays.size() < std::numeric_limits<uint16_t>::max()) {
         evaluateRows<uint16_t>(children, number_of_matchers, MatchExactly, start, length, output);
      } else {
         evaluateRows<uint32_t>(children, number_of_matchers, MatchExactly, start, length, output);
      }
   }
   return arrow::Status::OK();
}

template <bool MatchExactly>
std::string registerNOfFunction() {
   const std::string function_name = MatchExactly ? "rhydb_exactly_n_of" : "rhydb_at_least_n_of";
   const std::string summary = MatchExactly
                                  ? "Whether exactly n of the boolean arguments are true"
                                  : "Whether at least n of the boolean arguments are true";
   auto function = std::make_shared<arrow::compute::ScalarFunction>(
      function_name,
      arrow::compute::Arity::VarArgs(1),
      arrow::compute::FunctionDoc(summary, summary, {"number_of_matchers", "children"})
   );

   arrow::compute::ScalarKernel kernel;
   kernel.exec = nOfKernel<MatchExactly>;
   kernel.signature = arrow::compute::KernelSignature::Make(
      {arrow::int64(), arrow::boolean()}, arrow::boolean(), /*is_varargs=*/true
   );
   kernel.null_handling = arrow::compute::NullHandling::COMPUTED_PREALLOCATE;
   kernel.mem_allocation = arrow::compute::MemAllocation::PREALLOCATE;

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

arrow::compute::Expression NOfExpression::make(
   std::vector<arrow::compute::Expression> children,
   int64_t number_of_matchers,
   bool match_exactly
) {
   static const std::string at_least_function_name = registerNOfFunction<false>();
   static const std::string exactly_function_name = registerNOfFunction<true>();
   std::vector<arrow::compute::Expression> arguments;
   arguments.reserve(children.size() + 1);
   arguments.push_back(arrow::compute::literal(number_of_matchers));
   std::ranges::move(children, std::back_inserter(arguments));
   return arrow::compute::call(
      match_exactly ? exactly_function_name : at_least_function_name, std::move(arguments)
   );
}

}  // namespace rhydb::query_engine::exec_node
