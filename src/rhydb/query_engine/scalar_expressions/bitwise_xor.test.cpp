#include "rhydb/query_engine/scalar_expressions/bitwise_xor.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <arrow/type.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/query_engine/scalar_expressions/cast.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::query_engine::exec_node::columnTypeToArrowType;
using rhydb::query_engine::scalar_expressions::BitwiseXor;
using rhydb::query_engine::scalar_expressions::Cast;
using rhydb::query_engine::scalar_expressions::FieldRef;
using rhydb::query_engine::scalar_expressions::Int32Literal;
using rhydb::query_engine::scalar_expressions::Int64Literal;
using rhydb::query_engine::scalar_expressions::NullLiteral;
using rhydb::query_engine::scalar_expressions::ScalarExpression;
using rhydb::schema::ColumnIdentifier;
using rhydb::schema::DataType;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

// The int32 columns are `int_a` and `int_b`, the int64 columns are `long_a` and `long_b`. id_0
// holds small positive values, id_1 holds -1 and 0 (all bits set in the two's complement), id_2
// holds nulls, id_3 holds a value that does not fit into 32 bits, and id_4 holds values whose xor
// has a hash of a known value.
const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"int_a", 5},
      {"int_b", 3},
      {"long_a", 5},
      {"long_b", 3},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"int_a", -1},
      {"int_b", 0},
      {"long_a", -1},
      {"long_b", 0},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_2"},
      {"int_a", nullptr},
      {"int_b", nullptr},
      {"long_a", nullptr},
      {"long_b", nullptr},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_3"},
      {"int_a", 12},
      {"int_b", 10},
      {"long_a", 4294967296LL},
      {"long_b", 3},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_4"},
      {"int_a", 4},
      {"int_b", 0},
      {"long_a", 4},
      {"long_b", 1},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "bitwiseXor test"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "int_a"
      type: "int32"
    - name: "int_b"
      type: "int32"
    - name: "long_a"
      type: "int64"
    - name: "long_b"
      type: "int64"
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "ACGT"}},
   {{"gene1", "*"}},
};

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
   .without_unaligned_sequences = true,
};

nlohmann::json results(
   const nlohmann::json& id_0,
   const nlohmann::json& id_1,
   const nlohmann::json& id_2,
   const nlohmann::json& id_3,
   const nlohmann::json& id_4
) {
   return nlohmann::json({
      {{"primaryKey", "id_0"}, {"r", id_0}},
      {{"primaryKey", "id_1"}, {"r", id_1}},
      {{"primaryKey", "id_2"}, {"r", id_2}},
      {{"primaryKey", "id_3"}, {"r", id_3}},
      {{"primaryKey", "id_4"}, {"r", id_4}},
   });
}

// ---- column with column ----

const QueryTestScenario INT32_WITH_INT32_SCENARIO = {
   .name = "INT32_WITH_INT32",
   .query = "data.map({r := int_a.bitwiseXor(int_b)}).project({primaryKey, r})",
   .expected_query_result = results(6, -1, nullptr, 6, 4),
};

const QueryTestScenario INT64_WITH_INT64_SCENARIO = {
   .name = "INT64_WITH_INT64",
   .query = "data.map({r := long_a.bitwiseXor(long_b)}).project({primaryKey, r})",
   .expected_query_result = results(6, -1, nullptr, 4294967299LL, 5),
};

// An int32 is sign-extended: -1 xor 0 is -1, not 4294967295
const QueryTestScenario INT32_WITH_INT64_SCENARIO = {
   .name = "INT32_WITH_INT64",
   .query = "data.map({r := int_a.bitwiseXor(long_b)}).project({primaryKey, r})",
   .expected_query_result = results(6, -1, nullptr, 15, 5),
};

const QueryTestScenario INT64_WITH_INT32_SCENARIO = {
   .name = "INT64_WITH_INT32",
   .query = "data.map({r := long_a.bitwiseXor(int_b)}).project({primaryKey, r})",
   .expected_query_result = results(6, -1, nullptr, 4294967306LL, 4),
};

const QueryTestScenario SAME_COLUMN_TWICE_SCENARIO = {
   .name = "SAME_COLUMN_TWICE",
   .query = "data.map({r := int_a.bitwiseXor(int_a)}).project({primaryKey, r})",
   .expected_query_result = results(0, 0, nullptr, 0, 0),
};

// ---- literals ----

const QueryTestScenario INT64_COLUMN_WITH_LITERAL_SCENARIO = {
   .name = "INT64_COLUMN_WITH_LITERAL",
   .query = "data.map({r := long_a.bitwiseXor(1)}).project({primaryKey, r})",
   .expected_query_result = results(4, -2, nullptr, 4294967297LL, 5),
};

const QueryTestScenario INT32_COLUMN_WITH_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_LITERAL",
   .query = "data.map({r := int_a.bitwiseXor(1)}).project({primaryKey, r})",
   .expected_query_result = results(4, -2, nullptr, 13, 5),
};

const QueryTestScenario INT32_COLUMN_WITH_INT32_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_INT32_LITERAL",
   .query = "data.map({r := int_a.bitwiseXor(1::int32)}).project({primaryKey, r})",
   .expected_query_result = results(4, -2, nullptr, 13, 5),
};

// 3000000000 does not fit into an int32
const QueryTestScenario INT32_COLUMN_WITH_LARGE_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_LARGE_LITERAL",
   .query = "data.map({r := int_a.bitwiseXor(3000000000)}).project({primaryKey, r})",
   .expected_query_result =
      results(3000000005LL, -3000000001LL, nullptr, 3000000012LL, 3000000004LL),
};

const QueryTestScenario LITERAL_ON_LEFT_SCENARIO = {
   .name = "LITERAL_ON_LEFT",
   .query = "data.map({r := bitwiseXor(1, int_a)}).project({primaryKey, r})",
   .expected_query_result = results(4, -2, nullptr, 13, 5),
};

const QueryTestScenario TWO_LITERALS_SCENARIO = {
   .name = "TWO_LITERALS",
   .query = "data.map({r := bitwiseXor(123, 456)}).limit(1).project({r})",
   .expected_query_result = nlohmann::json({{{"r", 435}}}),
};

// ---- null arguments ----

const QueryTestScenario TYPED_NULL_INT64_SCENARIO = {
   .name = "TYPED_NULL_INT64",
   .query = "data.map({r := int_a.bitwiseXor(null::int64)}).project({primaryKey, r})",
   .expected_query_result = results(nullptr, nullptr, nullptr, nullptr, nullptr),
};

const QueryTestScenario TYPED_NULL_INT32_ON_LEFT_SCENARIO = {
   .name = "TYPED_NULL_INT32_ON_LEFT",
   .query = "data.map({r := bitwiseXor(null::int32, long_a)}).project({primaryKey, r})",
   .expected_query_result = results(nullptr, nullptr, nullptr, nullptr, nullptr),
};

const QueryTestScenario BARE_NULL_SCENARIO = {
   .name = "BARE_NULL",
   .query = "data.map({r := int_a.bitwiseXor(null)}).project({primaryKey, r})",
   .expected_error_message =
      "bitwiseXor() right argument must be a literal value (int, float, string, bool, or date), a "
      "column reference, or a scalar function call at 1:33",
};

// ---- composition ----

const QueryTestScenario FUNCTION_CALL_SYNTAX_SCENARIO = {
   .name = "FUNCTION_CALL_SYNTAX",
   .query = "data.map({r := bitwiseXor(int_a, int_b)}).project({primaryKey, r})",
   .expected_query_result = results(6, -1, nullptr, 6, 4),
};

const QueryTestScenario NESTED_METHOD_SYNTAX_SCENARIO = {
   .name = "NESTED_METHOD_SYNTAX",
   .query = "data.map({r := int_a.bitwiseXor(int_b).bitwiseXor(1)}).project({primaryKey, r})",
   .expected_query_result = results(7, -2, nullptr, 7, 5),
};

const QueryTestScenario FILTER_AFTER_MAP_SCENARIO = {
   .name = "FILTER_AFTER_MAP",
   .query = "data.map({r := int_a.bitwiseXor(int_b)}).filter(r > 5).project({primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}},
      {{"primaryKey", "id_3"}},
   }),
};

// Two stacked maps are merged into one, which inlines the lower expression into the upper one.
const QueryTestScenario ON_MAPPED_COLUMN_SCENARIO = {
   .name = "ON_MAPPED_COLUMN",
   .query =
      "data.map({x := int_a.bitwiseXor(int_b)}).map({r := x.bitwiseXor(1)}).project({primaryKey, "
      "r})",
   .expected_query_result = results(7, -2, nullptr, 7, 5),
};

// ---- filter on a table scan ----

const QueryTestScenario FILTER_ON_SCAN_SCENARIO = {
   .name = "FILTER_ON_SCAN",
   .query = "data.filter(int_a.bitwiseXor(1) > 3).project({primaryKey})",
   .expected_error_message =
      "A Comparison expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value",
};

}  // namespace

QUERY_TEST(
   BitwiseXorTest,
   TEST_DATA,
   ::testing::Values(
      INT32_WITH_INT32_SCENARIO,
      INT64_WITH_INT64_SCENARIO,
      INT32_WITH_INT64_SCENARIO,
      INT64_WITH_INT32_SCENARIO,
      SAME_COLUMN_TWICE_SCENARIO,
      INT64_COLUMN_WITH_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_INT32_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_LARGE_LITERAL_SCENARIO,
      LITERAL_ON_LEFT_SCENARIO,
      TWO_LITERALS_SCENARIO,
      TYPED_NULL_INT64_SCENARIO,
      TYPED_NULL_INT32_ON_LEFT_SCENARIO,
      BARE_NULL_SCENARIO,
      FUNCTION_CALL_SYNTAX_SCENARIO,
      NESTED_METHOD_SYNTAX_SCENARIO,
      FILTER_AFTER_MAP_SCENARIO,
      ON_MAPPED_COLUMN_SCENARIO,
      FILTER_ON_SCAN_SCENARIO
   )
);

namespace {

std::unique_ptr<ScalarExpression> column(
   const std::string& name,
   const rhydb::schema::DataTypePtr& type
) {
   return std::make_unique<FieldRef>(ColumnIdentifier{.name = name, .type = type});
}

std::unique_ptr<ScalarExpression> widenToInt64(std::unique_ptr<ScalarExpression> expression) {
   return std::make_unique<Cast>(std::move(expression), DataType::INT64);
}

// Binds the Arrow expression of `expression` to a schema with an int32 and an int64 column, which
// gives the type of the values Arrow computes, and expects it to be the type `expression` declares.
void expectDeclaredTypeIsComputedType(const BitwiseXor& expression) {
   const auto schema = arrow::schema({
      arrow::field("int32_column", arrow::int32()),
      arrow::field("int64_column", arrow::int64()),
   });
   const auto bound = expression.toArrowExpression().ValueOrDie().Bind(*schema).ValueOrDie();
   EXPECT_TRUE(bound.type()->Equals(*columnTypeToArrowType(expression.type())))
      << expression.toString() << " is declared "
      << rhydb::schema::dataTypeToString(expression.type()) << " but Arrow computes "
      << bound.type()->ToString();
}

TEST(BitwiseXor, isAnInt32OfTwoInt32) {
   const BitwiseXor expression{
      column("int32_column", DataType::INT32), column("int32_column", DataType::INT32)
   };
   EXPECT_EQ(expression.type(), DataType::INT32);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, isAnInt64OfTwoInt64) {
   const BitwiseXor expression{
      column("int64_column", DataType::INT64), column("int64_column", DataType::INT64)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

// The planner widens an int32 operand with a cast, so the expression gets two int64 operands.
TEST(BitwiseXor, isAnInt64OfWidenedInt32ColumnAndInt64Column) {
   const BitwiseXor expression{
      widenToInt64(column("int32_column", DataType::INT32)), column("int64_column", DataType::INT64)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

// Arrow narrows an integer literal that fits a smaller type before it picks the kernel.
TEST(BitwiseXor, isAnInt64OfWidenedInt32ColumnAndSmallInt64Literal) {
   const BitwiseXor expression{
      widenToInt64(column("int32_column", DataType::INT32)), std::make_unique<Int64Literal>(1)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, isAnInt64OfWidenedInt32ColumnAndLargeInt64Literal) {
   const BitwiseXor expression{
      widenToInt64(column("int32_column", DataType::INT32)),
      std::make_unique<Int64Literal>(3'000'000'000)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, isAnInt32OfInt32ColumnAndInt32Literal) {
   const BitwiseXor expression{
      column("int32_column", DataType::INT32), std::make_unique<Int32Literal>(1)
   };
   EXPECT_EQ(expression.type(), DataType::INT32);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, isAnInt64OfWidenedInt32ColumnAndInt64Null) {
   const BitwiseXor expression{
      widenToInt64(column("int32_column", DataType::INT32)),
      std::make_unique<NullLiteral>(DataType::INT64)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, isAnInt64OfInt64ColumnAndSmallInt64Literal) {
   const BitwiseXor expression{
      column("int64_column", DataType::INT64), std::make_unique<Int64Literal>(1)
   };
   EXPECT_EQ(expression.type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(expression);
}

TEST(BitwiseXor, printsItsArguments) {
   const BitwiseXor expression{
      column("int64_column", DataType::INT64), std::make_unique<Int64Literal>(1)
   };
   EXPECT_EQ(expression.toString(), "bitwiseXor(int64_column, 1)");
   EXPECT_EQ(expression.freeIUs().size(), 1U);
   EXPECT_EQ(expression.clone()->toString(), expression.toString());
}

}  // namespace
