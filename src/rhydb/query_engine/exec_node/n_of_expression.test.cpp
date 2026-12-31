#include "rhydb/query_engine/exec_node/n_of_expression.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>

#include <arrow/api.h>
#include <arrow/compute/exec.h>
#include <arrow/compute/expression.h>

namespace {

using rhydb::query_engine::exec_node::NOfExpression;

using Values = std::vector<std::optional<bool>>;

/// More rows than `ValueCounts` counts at once, so that the kernel evaluates them in two parts
constexpr int64_t ROW_COUNT = 70'000;
/// The arrays are sliced by this many rows, so that their bits do not start at a word boundary
constexpr int64_t SLICE_OFFSET = 3;

Values randomValues(std::mt19937& rng, double true_density, double null_density) {
   std::uniform_real_distribution<double> distribution(0.0, 1.0);
   Values values(ROW_COUNT);
   for (auto& value : values) {
      const double draw = distribution(rng);
      if (draw < null_density) {
         value = std::nullopt;
      } else {
         value = draw < null_density + true_density;
      }
   }
   return values;
}

std::shared_ptr<arrow::Array> toSlicedArray(const Values& values) {
   arrow::BooleanBuilder builder;
   for (int64_t row = 0; row < SLICE_OFFSET; ++row) {
      EXPECT_TRUE(builder.AppendNull().ok());
   }
   for (const auto& value : values) {
      EXPECT_TRUE((value.has_value() ? builder.Append(*value) : builder.AppendNull()).ok());
   }
   auto array = builder.Finish().ValueOrDie();
   return array->Slice(SLICE_OFFSET);
}

/// At least (or exactly) `number_of_matchers` of `true_count` true and `null_count` null children,
/// like `atLeast(n) && !atLeast(n + 1)` for exactly, in three-valued logic
std::optional<bool> expectedNOf(
   int64_t true_count,
   int64_t null_count,
   int64_t number_of_matchers,
   bool exactly
) {
   const auto at_least = [&](int64_t required) -> std::optional<bool> {
      if (true_count >= required) {
         return true;
      }
      if (true_count + null_count >= required) {
         return std::nullopt;
      }
      return false;
   };
   if (!exactly) {
      return at_least(number_of_matchers);
   }
   const auto at_least_n = at_least(number_of_matchers);
   const auto more_than_n = at_least(number_of_matchers + 1);
   if (at_least_n == false || more_than_n == true) {
      return false;
   }
   if (at_least_n == true && more_than_n == false) {
      return true;
   }
   return std::nullopt;
}

std::shared_ptr<arrow::Array> evaluate(
   const arrow::compute::Expression& expression,
   const std::shared_ptr<arrow::RecordBatch>& batch,
   int64_t exec_chunk_size
) {
   arrow::compute::ExecContext context;
   context.set_exec_chunksize(exec_chunk_size);
   auto bound = expression.Bind(*batch->schema(), &context).ValueOrDie();
   auto result =
      arrow::compute::ExecuteScalarExpression(bound, arrow::compute::ExecBatch(*batch), &context)
         .ValueOrDie();
   return result.make_array();
}

std::optional<bool> valueAt(const arrow::BooleanArray& array, int64_t row) {
   return array.IsNull(row) ? std::nullopt : std::optional<bool>{array.Value(row)};
}

/// The rows of `result` that differ from counting the children per row. The children are
/// `columns` plus scalars, of which `scalar_true_count` are true and `scalar_null_count` null.
int64_t countMismatches(
   const arrow::BooleanArray& result,
   const std::vector<Values>& columns,
   int64_t scalar_true_count,
   int64_t scalar_null_count,
   int64_t number_of_matchers,
   bool exactly
) {
   int64_t mismatches = 0;
   for (int64_t row = 0; row < ROW_COUNT; ++row) {
      int64_t true_count = scalar_true_count;
      int64_t null_count = scalar_null_count;
      for (const auto& column : columns) {
         const auto& value = column[row];
         null_count += value.has_value() ? 0 : 1;
         true_count += value.value_or(false) ? 1 : 0;
      }
      const auto expected = expectedNOf(true_count, null_count, number_of_matchers, exactly);
      mismatches += valueAt(result, row) == expected ? 0 : 1;
   }
   return mismatches;
}

class NOfExpressionTest : public ::testing::TestWithParam<int64_t> {};

TEST_P(NOfExpressionTest, matchesCountingEveryRow) {
   const int64_t exec_chunk_size = GetParam();
   std::mt19937 rng{1931};  // NOLINT(bugprone-random-generator-seed): reproducible
   const std::vector<std::pair<double, double>> densities = {
      {0.5, 0.0},
      {0.5, 0.2},
      {0.01, 0.0},
      {0.9, 0.05},
      {0.3, 0.3},
      {0.0, 0.0},
      {0.5, 0.0},
   };
   std::vector<Values> columns;
   arrow::FieldVector fields;
   arrow::ArrayVector arrays;
   std::vector<arrow::compute::Expression> children;
   for (size_t index = 0; index < densities.size(); ++index) {
      columns.push_back(randomValues(rng, densities[index].first, densities[index].second));
      const std::string name = "c" + std::to_string(index);
      fields.push_back(arrow::field(name, arrow::boolean()));
      arrays.push_back(toSlicedArray(columns.back()));
      children.push_back(arrow::compute::field_ref(name));
   }
   // Scalar children count towards every row
   children.push_back(arrow::compute::literal(true));
   children.push_back(arrow::compute::literal(false));
   children.push_back(arrow::compute::literal(arrow::MakeNullScalar(arrow::boolean())));
   const int64_t scalar_true_count = 1;
   const int64_t scalar_null_count = 1;
   const auto batch = arrow::RecordBatch::Make(arrow::schema(fields), ROW_COUNT, arrays);

   const auto child_count = static_cast<int64_t>(children.size());
   for (const bool exactly : {false, true}) {
      for (int64_t number_of_matchers = -1; number_of_matchers <= child_count + 1;
           ++number_of_matchers) {
         SCOPED_TRACE(
            ::testing::Message() << "n = " << number_of_matchers << ", exactly = " << exactly
         );
         const auto result = std::static_pointer_cast<arrow::BooleanArray>(evaluate(
            NOfExpression::make(children, number_of_matchers, exactly), batch, exec_chunk_size
         ));
         ASSERT_EQ(result->length(), ROW_COUNT);
         EXPECT_EQ(
            countMismatches(
               *result, columns, scalar_true_count, scalar_null_count, number_of_matchers, exactly
            ),
            0
         );
      }
   }
}

// An unlimited chunk size passes all rows to one kernel call, which then counts them in two parts.
// A small one writes the result into slices of the output that do not start at a word boundary.
INSTANTIATE_TEST_SUITE_P(
   ExecChunkSizes,
   NOfExpressionTest,
   ::testing::Values(std::numeric_limits<int64_t>::max(), 1'000)
);

/// One boolean column `a` that is true, false and null in its three rows
std::shared_ptr<arrow::RecordBatch> trueFalseAndNullRows() {
   return arrow::RecordBatch::Make(
      arrow::schema({arrow::field("a", arrow::boolean())}),
      3,
      {toSlicedArray({true, false, std::nullopt})}
   );
}

/// Evaluates n-of over `child_count` references to the column of `trueFalseAndNullRows`, so that in
/// each row all children are true, false or null, and compares the rows with counting them
void expectNOfOfRepeatedColumn(int64_t child_count, int64_t number_of_matchers, bool exactly) {
   SCOPED_TRACE(
      ::testing::Message() << child_count << " children, n = " << number_of_matchers
                           << ", exactly = " << exactly
   );
   const std::vector<arrow::compute::Expression> children(
      static_cast<size_t>(child_count), arrow::compute::field_ref("a")
   );
   const auto result = std::static_pointer_cast<arrow::BooleanArray>(evaluate(
      NOfExpression::make(children, number_of_matchers, exactly),
      trueFalseAndNullRows(),
      std::numeric_limits<int64_t>::max()
   ));
   ASSERT_EQ(result->length(), 3);
   EXPECT_EQ(valueAt(*result, 0), expectedNOf(child_count, 0, number_of_matchers, exactly));
   EXPECT_EQ(valueAt(*result, 1), expectedNOf(0, 0, number_of_matchers, exactly));
   EXPECT_EQ(valueAt(*result, 2), expectedNOf(0, child_count, number_of_matchers, exactly));
}

TEST(NOfExpression, matchesCountingAtTheCounterWidthBoundary) {
   // From 65535 children that are not scalars on, the counters are 32 instead of 16 bits wide.
   // At least n children compares with the largest count, n itself. Exactly n also compares with
   // n + 1, one above the number of children, which must not overflow the counters either.
   for (const int64_t child_count : {int64_t{65'534}, int64_t{65'535}}) {
      expectNOfOfRepeatedColumn(child_count, child_count, /*exactly=*/false);
      expectNOfOfRepeatedColumn(child_count, child_count, /*exactly=*/true);
   }
}

TEST(NOfExpression, extremeThresholdsDoNotOverflow) {
   // With a true scalar next to an array child, `n - 1` and `n + 1` would overflow at the limits
   // of int64
   const auto batch = trueFalseAndNullRows();
   const std::vector<arrow::compute::Expression> children = {
      arrow::compute::field_ref("a"),
      arrow::compute::literal(true),
   };
   const auto evaluate_n_of = [&](int64_t number_of_matchers, bool exactly) {
      return std::static_pointer_cast<arrow::BooleanArray>(evaluate(
         NOfExpression::make(children, number_of_matchers, exactly),
         batch,
         std::numeric_limits<int64_t>::max()
      ));
   };
   const int64_t min = std::numeric_limits<int64_t>::min();
   const int64_t max = std::numeric_limits<int64_t>::max();
   for (int64_t row = 0; row < 3; ++row) {
      SCOPED_TRACE(::testing::Message() << "row " << row);
      EXPECT_EQ(valueAt(*evaluate_n_of(min, false), row), true);
      EXPECT_EQ(valueAt(*evaluate_n_of(min, true), row), false);
      EXPECT_EQ(valueAt(*evaluate_n_of(max, false), row), false);
      EXPECT_EQ(valueAt(*evaluate_n_of(max, true), row), false);
   }
}

TEST(NOfExpression, nestingIsLinear) {
   // Expanding exactly-n into two thresholds would evaluate the innermost child 4^40 times
   const auto batch = arrow::RecordBatch::Make(
      arrow::schema({arrow::field("a", arrow::boolean()), arrow::field("b", arrow::boolean())}),
      3,
      {toSlicedArray({true, false, std::nullopt}), toSlicedArray({true, true, true})}
   );
   // Exactly one of `x` and `b` is `x` xor `b`, so with `b` true it alternates between `!a` and `a`
   auto expression = arrow::compute::field_ref("a");
   for (int depth = 0; depth < 40; ++depth) {
      expression = NOfExpression::make({expression, arrow::compute::field_ref("b")}, 1, true);
   }
   const auto result = std::static_pointer_cast<arrow::BooleanArray>(
      evaluate(expression, batch, arrow::compute::kDefaultExecChunksize)
   );
   ASSERT_EQ(result->length(), 3);
   EXPECT_TRUE(result->IsValid(0) && result->Value(0));
   EXPECT_TRUE(result->IsValid(1) && !result->Value(1));
   EXPECT_TRUE(result->IsNull(2));
}

}  // namespace
