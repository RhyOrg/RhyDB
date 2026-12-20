#include "rhydb/query_engine/scalar_expressions/literal.h"

#include <arrow/compute/api.h>
#include <arrow/scalar.h>
#include <arrow/type.h>
#include <gtest/gtest.h>

#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

namespace {

using rhydb::schema::DataType;

TEST(NullLiteral, hasTheTypeItIsGiven) {
   for (const auto& type : {DataType::INT32, DataType::FLOAT, DataType::STRING}) {
      const NullLiteral literal{type};
      EXPECT_EQ(literal.type(), type);
      EXPECT_EQ(literal.clone()->type(), type);
      EXPECT_EQ(literal.toString(), "null");
      EXPECT_TRUE(literal.freeIUs().empty());
   }
}

TEST(NullLiteral, evaluatesToANullOfItsType) {
   for (const auto& type : {DataType::INT32, DataType::FLOAT, DataType::STRING}) {
      const auto expression = NullLiteral{type}.toArrowExpression().ValueOrDie();
      const auto bound = expression.Bind(arrow::Schema{{}}).ValueOrDie();
      const auto value =
         arrow::compute::ExecuteScalarExpression(bound, arrow::compute::ExecBatch{{}, 1})
            .ValueOrDie();
      ASSERT_TRUE(value.is_scalar());
      EXPECT_TRUE(
         value.scalar()->Equals(*arrow::MakeNullScalar(exec_node::columnTypeToArrowType(type)))
      );
   }
}

TEST(TimestampLiteral, hasTheTimestampType) {
   const TimestampLiteral literal{1'797'411'795'123'456};
   EXPECT_EQ(literal.type(), DataType::TIMESTAMP);
   EXPECT_EQ(literal.clone()->type(), DataType::TIMESTAMP);
   EXPECT_EQ(literal.toString(), "'2026-12-16T09:03:15.123456Z'");
   EXPECT_TRUE(literal.freeIUs().empty());
}

TEST(TimestampLiteral, evaluatesToATimestampInMicrosecondsAndUtc) {
   const auto expression = TimestampLiteral{1'797'411'795'123'456}.toArrowExpression().ValueOrDie();
   const auto bound = expression.Bind(arrow::Schema{{}}).ValueOrDie();
   const auto value =
      arrow::compute::ExecuteScalarExpression(bound, arrow::compute::ExecBatch{{}, 1}).ValueOrDie();
   ASSERT_TRUE(value.is_scalar());
   EXPECT_TRUE(value.scalar()->Equals(
      *arrow::MakeScalar(arrow::timestamp(arrow::TimeUnit::MICRO, "UTC"), 1'797'411'795'123'456)
          .ValueOrDie()
   ));
}

}  // namespace

}  // namespace rhydb::query_engine::scalar_expressions
