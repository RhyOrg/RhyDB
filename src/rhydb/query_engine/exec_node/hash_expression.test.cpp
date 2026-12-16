#include "rhydb/query_engine/exec_node/hash_expression.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

#include <arrow/acero/exec_plan.h>
#include <arrow/acero/options.h>
#include <arrow/api.h>
#include <arrow/compute/expression.h>

namespace {

using rhydb::query_engine::exec_node::HashExpression;

arrow::Result<std::shared_ptr<arrow::Table>> makeIntTable(
   const std::vector<std::optional<int64_t>>& values
) {
   arrow::Int64Builder builder;
   for (const auto& value : values) {
      ARROW_RETURN_NOT_OK(value.has_value() ? builder.Append(*value) : builder.AppendNull());
   }
   ARROW_ASSIGN_OR_RAISE(auto array, builder.Finish());
   return arrow::Table::Make(arrow::schema({arrow::field("i", arrow::int64())}), {array});
}

arrow::Result<std::shared_ptr<arrow::Table>> runProjection(
   const std::shared_ptr<arrow::Table>& input_table,
   const arrow::compute::Expression& expression
) {
   ARROW_ASSIGN_OR_RAISE(auto plan, arrow::acero::ExecPlan::Make());
   ARROW_ASSIGN_OR_RAISE(
      auto* node,
      arrow::acero::MakeExecNode(
         "table_source", plan.get(), {}, arrow::acero::TableSourceNodeOptions{input_table}
      )
   );
   ARROW_ASSIGN_OR_RAISE(
      node,
      arrow::acero::MakeExecNode(
         "project", plan.get(), {node}, arrow::acero::ProjectNodeOptions({expression})
      )
   );
   std::shared_ptr<arrow::Table> result_table;
   ARROW_RETURN_NOT_OK(
      arrow::acero::MakeExecNode(
         "table_sink", plan.get(), {node}, arrow::acero::TableSinkNodeOptions{&result_table}
      )
         .status()
   );
   plan->StartProducing();
   ARROW_RETURN_NOT_OK(plan->finished().status());
   return result_table;
}

}  // namespace

TEST(HashExpression, hashesValuesAndKeepsNull) {
   const auto input = makeIntTable({0, 1, std::nullopt, 42, -1}).ValueOrDie();

   const auto table =
      runProjection(input, HashExpression::make(arrow::compute::field_ref("i"))).ValueOrDie();

   const auto column = table->column(0)->chunk(0);
   const auto& hashes = static_cast<const arrow::Int64Array&>(*column);
   ASSERT_EQ(hashes.length(), 5);
   EXPECT_EQ(hashes.Value(0), -7160610219483255062);
   EXPECT_EQ(hashes.Value(1), 2717770620714153248);
   EXPECT_TRUE(hashes.IsNull(2));
   EXPECT_EQ(hashes.Value(3), 3250621881602310087);
   EXPECT_EQ(hashes.Value(4), 4383717382385014336);
}

TEST(HashExpression, hashesScalarInput) {
   const auto input = makeIntTable({7, 8}).ValueOrDie();

   const auto table =
      runProjection(input, HashExpression::make(arrow::compute::literal(static_cast<int64_t>(5))))
         .ValueOrDie();

   const auto column = table->column(0)->chunk(0);
   const auto& hashes = static_cast<const arrow::Int64Array&>(*column);
   ASSERT_EQ(hashes.length(), 2);
   EXPECT_EQ(hashes.Value(0), -457672154219356963);
   EXPECT_EQ(hashes.Value(1), -457672154219356963);
}

TEST(HashExpression, hashesNullScalarToNull) {
   const auto input = makeIntTable({7, 8}).ValueOrDie();

   const auto table =
      runProjection(
         input,
         HashExpression::make(arrow::compute::literal(std::make_shared<arrow::Int64Scalar>()))
      )
         .ValueOrDie();

   EXPECT_EQ(table->num_rows(), 2);
   EXPECT_EQ(table->column(0)->null_count(), 2);
}

TEST(HashExpression, handlesEmptyInput) {
   const auto input = makeIntTable({}).ValueOrDie();

   const auto table =
      runProjection(input, HashExpression::make(arrow::compute::field_ref("i"))).ValueOrDie();

   EXPECT_EQ(table->num_rows(), 0);
}
