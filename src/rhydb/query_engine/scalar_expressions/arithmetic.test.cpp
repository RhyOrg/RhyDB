#include "rhydb/query_engine/scalar_expressions/arithmetic.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>
#include <arrow/type.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::query_engine::exec_node::columnTypeToArrowType;
using rhydb::query_engine::scalar_expressions::Arithmetic;
using rhydb::query_engine::scalar_expressions::FieldRef;
using rhydb::query_engine::scalar_expressions::FloatLiteral;
using rhydb::query_engine::scalar_expressions::Int32Literal;
using rhydb::query_engine::scalar_expressions::Int64Literal;
using rhydb::query_engine::scalar_expressions::NullLiteral;
using rhydb::query_engine::scalar_expressions::ScalarExpression;
using rhydb::schema::ColumnIdentifier;
using rhydb::schema::DataType;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"int_a", 5},
      {"int_b", 3},
      {"long_a", 5},
      {"long_b", 3},
      {"float_a", 1.5},
      {"float_b", 2.25},
      {"name", "a"},
      {"birthday", "2020-01-01"},
      {"flag", true},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_1"},
      {"int_a", -1},
      {"int_b", 0},
      {"long_a", -1},
      {"long_b", 0},
      {"float_a", -0.5},
      {"float_b", 0.5},
      {"name", "b"},
      {"birthday", "2020-01-02"},
      {"flag", false},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_2"},
      {"int_a", nullptr},
      {"int_b", nullptr},
      {"long_a", nullptr},
      {"long_b", nullptr},
      {"float_a", nullptr},
      {"float_b", nullptr},
      {"name", nullptr},
      {"birthday", nullptr},
      {"flag", nullptr},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_3"},
      {"int_a", 12},
      {"int_b", 10},
      {"long_a", 4294967296LL},
      {"long_b", 3},
      {"float_a", 10000000000.0},
      {"float_b", 1.0},
      {"name", "c"},
      {"birthday", "2020-01-03"},
      {"flag", true},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
   {
      {"primaryKey", "id_4"},
      {"int_a", 2147483647},
      {"int_b", 0},
      {"long_a", 9223372036854775807LL},
      {"long_b", 0},
      {"float_a", 0.125},
      {"float_b", 0.25},
      {"name", "d"},
      {"birthday", "2020-01-04"},
      {"flag", false},
      {"segment1", nullptr},
      {"gene1", nullptr},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "arithmetic test"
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
    - name: "float_a"
      type: "float"
    - name: "float_b"
      type: "float"
    - name: "name"
      type: "string"
    - name: "birthday"
      type: "date"
    - name: "flag"
      type: "boolean"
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
   .query = "data.map({r := int_a + int_b}).project({primaryKey, r})",
   .expected_query_result = results(8, -1, nullptr, 22, 2147483647),
};

const QueryTestScenario INT64_WITH_INT64_SCENARIO = {
   .name = "INT64_WITH_INT64",
   .query = "data.map({r := long_a + long_b}).project({primaryKey, r})",
   .expected_query_result = results(8, -1, nullptr, 4294967299LL, 9223372036854775807LL),
};

const QueryTestScenario FLOAT_WITH_FLOAT_SCENARIO = {
   .name = "FLOAT_WITH_FLOAT",
   .query = "data.map({r := float_a + float_b}).project({primaryKey, r})",
   .expected_query_result = results(3.75, 0.0, nullptr, 10000000001.0, 0.375),
};

const QueryTestScenario SAME_COLUMN_TWICE_SCENARIO = {
   .name = "SAME_COLUMN_TWICE",
   .query = "data.map({r := int_b + int_b}).project({primaryKey, r})",
   .expected_query_result = results(6, 0, nullptr, 20, 0),
};

// ---- literals ----

// An integer literal takes the type int32 of the column
const QueryTestScenario INT32_COLUMN_WITH_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_LITERAL",
   .query = "data.map({r := int_b + 1}).project({primaryKey, r})",
   .expected_query_result = results(4, 1, nullptr, 11, 1),
};

const QueryTestScenario INT32_COLUMN_WITH_NEGATIVE_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_NEGATIVE_LITERAL",
   .query = "data.map({r := int_b + -1}).project({primaryKey, r})",
   .expected_query_result = results(2, -1, nullptr, 9, -1),
};

const QueryTestScenario INT32_COLUMN_WITH_INT32_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_INT32_LITERAL",
   .query = "data.map({r := int_b + 1::int32}).project({primaryKey, r})",
   .expected_query_result = results(4, 1, nullptr, 11, 1),
};

const QueryTestScenario INT64_COLUMN_WITH_LITERAL_SCENARIO = {
   .name = "INT64_COLUMN_WITH_LITERAL",
   .query = "data.map({r := long_b + 1}).project({primaryKey, r})",
   .expected_query_result = results(4, 1, nullptr, 4, 1),
};

const QueryTestScenario INT64_COLUMN_WITH_LARGE_LITERAL_SCENARIO = {
   .name = "INT64_COLUMN_WITH_LARGE_LITERAL",
   .query = "data.map({r := long_b + 3000000000}).project({primaryKey, r})",
   .expected_query_result =
      results(3000000003LL, 3000000000LL, nullptr, 3000000003LL, 3000000000LL),
};

const QueryTestScenario LITERAL_ON_LEFT_SCENARIO = {
   .name = "LITERAL_ON_LEFT",
   .query = "data.map({r := 1 + int_b}).project({primaryKey, r})",
   .expected_query_result = results(4, 1, nullptr, 11, 1),
};

// An integer literal takes the type float of the column
const QueryTestScenario FLOAT_COLUMN_WITH_INTEGER_LITERAL_SCENARIO = {
   .name = "FLOAT_COLUMN_WITH_INTEGER_LITERAL",
   .query = "data.map({r := float_b + 1}).project({primaryKey, r})",
   .expected_query_result = results(3.25, 1.5, nullptr, 2.0, 1.25),
};

const QueryTestScenario FLOAT_COLUMN_WITH_FLOAT_LITERAL_SCENARIO = {
   .name = "FLOAT_COLUMN_WITH_FLOAT_LITERAL",
   .query = "data.map({r := float_b + 0.5}).project({primaryKey, r})",
   .expected_query_result = results(2.75, 1.0, nullptr, 1.5, 0.75),
};

const QueryTestScenario TWO_INTEGER_LITERALS_SCENARIO = {
   .name = "TWO_INTEGER_LITERALS",
   .query = "data.map({r := 1 + 2}).limit(1).project({r})",
   .expected_query_result = nlohmann::json({{{"r", 3}}}),
};

// The integer literal takes the type float of the other literal
const QueryTestScenario INTEGER_AND_FLOAT_LITERAL_SCENARIO = {
   .name = "INTEGER_AND_FLOAT_LITERAL",
   .query = "data.map({r := 1 + 1.5}).limit(1).project({r})",
   .expected_query_result = nlohmann::json({{{"r", 2.5}}}),
};

// 3000000000 does not fit into an int32
const QueryTestScenario INT32_COLUMN_WITH_LARGE_LITERAL_SCENARIO = {
   .name = "INT32_COLUMN_WITH_LARGE_LITERAL",
   .query = "data.map({r := int_b + 3000000000}).project({primaryKey, r})",
   .expected_error_message =
      "'+': cannot cast 3000000000 from INT64 to INT32: Integer value 3000000000 not in range: "
      "-2147483648 to 2147483647",
};

// ---- null arguments ----

const QueryTestScenario TYPED_NULL_INT32_SCENARIO = {
   .name = "TYPED_NULL_INT32",
   .query = "data.map({r := int_a + null::int32}).project({primaryKey, r})",
   .expected_query_result = results(nullptr, nullptr, nullptr, nullptr, nullptr),
};

const QueryTestScenario TYPED_NULL_INT64_ON_LEFT_SCENARIO = {
   .name = "TYPED_NULL_INT64_ON_LEFT",
   .query = "data.map({r := null::int64 + long_a}).project({primaryKey, r})",
   .expected_query_result = results(nullptr, nullptr, nullptr, nullptr, nullptr),
};

const QueryTestScenario BARE_NULL_SCENARIO = {
   .name = "BARE_NULL",
   .query = "data.map({r := int_a + null}).project({primaryKey, r})",
   .expected_error_message =
      "'+' right operand must be a literal value (int, float, string, bool, or date), a column "
      "reference, or a scalar function call at 1:24",
};

// ---- operand types ----

const QueryTestScenario INT32_WITH_INT64_SCENARIO = {
   .name = "INT32_WITH_INT64",
   .query = "data.map({r := int_a + long_a}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but int_a is of type INT32 and long_a is of "
      "type INT64; cast one of them, e.g. int_a::int64",
};

const QueryTestScenario INT64_WITH_INT32_SCENARIO = {
   .name = "INT64_WITH_INT32",
   .query = "data.map({r := long_a + int_a}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but long_a is of type INT64 and int_a is of "
      "type INT32; cast one of them, e.g. int_a::int64",
};

const QueryTestScenario INT32_WITH_FLOAT_SCENARIO = {
   .name = "INT32_WITH_FLOAT",
   .query = "data.map({r := int_a + float_a}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but int_a is of type INT32 and float_a is of "
      "type FLOAT; cast one of them, e.g. int_a::float",
};

const QueryTestScenario INT64_WITH_FLOAT_SCENARIO = {
   .name = "INT64_WITH_FLOAT",
   .query = "data.map({r := float_a + long_a}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but float_a is of type FLOAT and long_a is of "
      "type INT64; cast one of them, e.g. long_a::float",
};

// The hint parenthesizes an operand that is not a name
const QueryTestScenario HINT_FOR_COMPOUND_OPERAND_SCENARIO = {
   .name = "HINT_FOR_COMPOUND_OPERAND",
   .query = "data.map({r := (int_a + int_b) + long_a}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but int_a + int_b is of type INT32 and long_a is "
      "of type INT64; cast one of them, e.g. (int_a + int_b)::int64",
};

const QueryTestScenario CAST_TO_INT64_SCENARIO = {
   .name = "CAST_TO_INT64",
   .query = "data.map({r := int_b::int64 + long_a}).project({primaryKey, r})",
   .expected_query_result = results(8, -1, nullptr, 4294967306LL, 9223372036854775807LL),
};

const QueryTestScenario CAST_TO_FLOAT_SCENARIO = {
   .name = "CAST_TO_FLOAT",
   .query = "data.map({r := int_b::float + float_b}).project({primaryKey, r})",
   .expected_query_result = results(5.25, 0.5, nullptr, 11.0, 0.25),
};

const QueryTestScenario STRING_ON_LEFT_SCENARIO = {
   .name = "STRING_ON_LEFT",
   .query = "data.map({r := name + 'x'}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the left operand name must be an int32, int64 or float, but is of type STRING; use "
      "concat() to concatenate strings",
};

const QueryTestScenario STRING_LITERAL_ON_RIGHT_SCENARIO = {
   .name = "STRING_LITERAL_ON_RIGHT",
   .query = "data.map({r := 1 + 'x'}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the right operand 'x' must be an int32, int64 or float, but is of type STRING; use "
      "concat() to concatenate strings",
};

const QueryTestScenario DATE_SCENARIO = {
   .name = "DATE",
   .query = "data.map({r := birthday + 1}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the left operand birthday must be an int32, int64 or float, but is of type DATE32",
};

const QueryTestScenario BOOLEAN_SCENARIO = {
   .name = "BOOLEAN",
   .query = "data.map({r := 1 + flag}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the right operand flag must be an int32, int64 or float, but is of type BOOL",
};

// ---- overflow ----

const QueryTestScenario INT32_OVERFLOW_SCENARIO = {
   .name = "INT32_OVERFLOW",
   .query = "data.map({r := int_a + 1}).project({primaryKey, r})",
   .expected_error_message = "Request Id [some_id] - Query execution error: overflow",
};

const QueryTestScenario INT64_OVERFLOW_SCENARIO = {
   .name = "INT64_OVERFLOW",
   .query = "data.map({r := long_a + 1}).project({primaryKey, r})",
   .expected_error_message = "Request Id [some_id] - Query execution error: overflow",
};

// ---- syntax and composition ----

const QueryTestScenario FUNCTION_CALL_SYNTAX_SCENARIO = {
   .name = "FUNCTION_CALL_SYNTAX",
   .query = "data.map({r := \"+\"(int_a, int_b)}).project({primaryKey, r})",
   .expected_query_result = results(8, -1, nullptr, 22, 2147483647),
};

const QueryTestScenario METHOD_CALL_SYNTAX_SCENARIO = {
   .name = "METHOD_CALL_SYNTAX",
   .query = "data.map({r := int_a.\"+\"(int_b)}).project({primaryKey, r})",
   .expected_query_result = results(8, -1, nullptr, 22, 2147483647),
};

const QueryTestScenario CHAIN_SCENARIO = {
   .name = "CHAIN",
   .query = "data.map({r := int_b + int_b + 1}).project({primaryKey, r})",
   .expected_query_result = results(7, 1, nullptr, 21, 1),
};

const QueryTestScenario PARENTHESES_SCENARIO = {
   .name = "PARENTHESES",
   .query = "data.map({r := int_b + (int_b + 1)}).project({primaryKey, r})",
   .expected_query_result = results(7, 1, nullptr, 21, 1),
};

// `+` binds tighter than `::`, so the cast applies to the second operand only
const QueryTestScenario CAST_BINDS_TIGHTER_SCENARIO = {
   .name = "CAST_BINDS_TIGHTER",
   .query = "data.map({r := int_b + int_b::float}).project({primaryKey, r})",
   .expected_error_message =
      "'+': the operands must have the same type, but int_b is of type INT32 and int_b::float is "
      "of type FLOAT; cast one of them, e.g. int_b::float",
};

const QueryTestScenario SUM_IN_FUNCTION_ARGUMENT_SCENARIO = {
   .name = "SUM_IN_FUNCTION_ARGUMENT",
   .query = "data.map({r := (int_b + 1)::string.concat('!')}).project({primaryKey, r})",
   .expected_query_result = results("4!", "1!", nullptr, "11!", "1!"),
};

const QueryTestScenario FILTER_AFTER_MAP_SCENARIO = {
   .name = "FILTER_AFTER_MAP",
   .query = "data.map({r := int_a + int_b}).filter(r > 5).project({primaryKey})",
   .expected_query_result = nlohmann::json({
      {{"primaryKey", "id_0"}},
      {{"primaryKey", "id_3"}},
      {{"primaryKey", "id_4"}},
   }),
};

// Two stacked maps are merged into one, which inlines the lower expression into the upper one.
const QueryTestScenario ON_MAPPED_COLUMN_SCENARIO = {
   .name = "ON_MAPPED_COLUMN",
   .query = "data.map({x := int_b + int_b}).map({r := x + 1}).project({primaryKey, r})",
   .expected_query_result = results(7, 1, nullptr, 21, 1),
};

const QueryTestScenario IN_TABLE_LITERAL_SCENARIO = {
   .name = "IN_TABLE_LITERAL",
   .query = "table({{a := 1 + 2, b := 'x'}}).project({a})",
   .expected_query_result = nlohmann::json({{{"a", 3}}}),
};

const QueryTestScenario WRONG_ARGUMENT_COUNT_SCENARIO = {
   .name = "WRONG_ARGUMENT_COUNT",
   .query = "data.map({r := \"+\"(int_a)}).project({primaryKey, r})",
   .expected_error_message = "+() requires argument 'right'",
};

// ---- filter on a table scan ----

const QueryTestScenario FILTER_ON_SCAN_SCENARIO = {
   .name = "FILTER_ON_SCAN",
   .query = "data.filter(int_b + 1 > 3).project({primaryKey})",
   .expected_error_message =
      "A Comparison expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value",
};

}  // namespace

QUERY_TEST(
   ArithmeticTest,
   TEST_DATA,
   ::testing::Values(
      INT32_WITH_INT32_SCENARIO,
      INT64_WITH_INT64_SCENARIO,
      FLOAT_WITH_FLOAT_SCENARIO,
      SAME_COLUMN_TWICE_SCENARIO,
      INT32_COLUMN_WITH_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_NEGATIVE_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_INT32_LITERAL_SCENARIO,
      INT64_COLUMN_WITH_LITERAL_SCENARIO,
      INT64_COLUMN_WITH_LARGE_LITERAL_SCENARIO,
      LITERAL_ON_LEFT_SCENARIO,
      FLOAT_COLUMN_WITH_INTEGER_LITERAL_SCENARIO,
      FLOAT_COLUMN_WITH_FLOAT_LITERAL_SCENARIO,
      TWO_INTEGER_LITERALS_SCENARIO,
      INTEGER_AND_FLOAT_LITERAL_SCENARIO,
      INT32_COLUMN_WITH_LARGE_LITERAL_SCENARIO,
      TYPED_NULL_INT32_SCENARIO,
      TYPED_NULL_INT64_ON_LEFT_SCENARIO,
      BARE_NULL_SCENARIO,
      INT32_WITH_INT64_SCENARIO,
      INT64_WITH_INT32_SCENARIO,
      INT32_WITH_FLOAT_SCENARIO,
      INT64_WITH_FLOAT_SCENARIO,
      HINT_FOR_COMPOUND_OPERAND_SCENARIO,
      CAST_TO_INT64_SCENARIO,
      CAST_TO_FLOAT_SCENARIO,
      STRING_ON_LEFT_SCENARIO,
      STRING_LITERAL_ON_RIGHT_SCENARIO,
      DATE_SCENARIO,
      BOOLEAN_SCENARIO,
      INT32_OVERFLOW_SCENARIO,
      INT64_OVERFLOW_SCENARIO,
      FUNCTION_CALL_SYNTAX_SCENARIO,
      METHOD_CALL_SYNTAX_SCENARIO,
      CHAIN_SCENARIO,
      PARENTHESES_SCENARIO,
      CAST_BINDS_TIGHTER_SCENARIO,
      SUM_IN_FUNCTION_ARGUMENT_SCENARIO,
      FILTER_AFTER_MAP_SCENARIO,
      ON_MAPPED_COLUMN_SCENARIO,
      IN_TABLE_LITERAL_SCENARIO,
      WRONG_ARGUMENT_COUNT_SCENARIO,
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

std::unique_ptr<Arithmetic> sum(
   std::unique_ptr<ScalarExpression> left,
   std::unique_ptr<ScalarExpression> right
) {
   return std::make_unique<Arithmetic>(
      Arithmetic::Operation::ADD, std::move(left), std::move(right)
   );
}

// Binds the Arrow expression of `expression` to a schema with an int32, an int64 and a float
// column, which gives the type of the values Arrow computes, and expects it to be the type
// `expression` declares.
void expectDeclaredTypeIsComputedType(const Arithmetic& expression) {
   const auto schema = arrow::schema({
      arrow::field("int32_column", arrow::int32()),
      arrow::field("int64_column", arrow::int64()),
      arrow::field("float_column", arrow::float64()),
   });
   const auto bound = expression.toArrowExpression().ValueOrDie().Bind(*schema).ValueOrDie();
   EXPECT_TRUE(bound.type()->Equals(*columnTypeToArrowType(expression.type())))
      << expression.toString() << " is declared "
      << rhydb::schema::dataTypeToString(expression.type()) << " but Arrow computes "
      << bound.type()->ToString();
}

TEST(Arithmetic, isAnInt32OfTwoInt32) {
   const auto expression =
      sum(column("int32_column", DataType::INT32), column("int32_column", DataType::INT32));
   EXPECT_EQ(expression->type(), DataType::INT32);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAnInt64OfTwoInt64) {
   const auto expression =
      sum(column("int64_column", DataType::INT64), column("int64_column", DataType::INT64));
   EXPECT_EQ(expression->type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAFloatOfTwoFloat) {
   const auto expression =
      sum(column("float_column", DataType::FLOAT), column("float_column", DataType::FLOAT));
   EXPECT_EQ(expression->type(), DataType::FLOAT);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAnInt64OfInt64ColumnAndSmallInt64Literal) {
   const auto expression =
      sum(column("int64_column", DataType::INT64), std::make_unique<Int64Literal>(1));
   EXPECT_EQ(expression->type(), DataType::INT64);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAnInt32OfInt32ColumnAndInt32Literal) {
   const auto expression =
      sum(column("int32_column", DataType::INT32), std::make_unique<Int32Literal>(1));
   EXPECT_EQ(expression->type(), DataType::INT32);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAFloatOfFloatColumnAndFloatLiteral) {
   const auto expression =
      sum(column("float_column", DataType::FLOAT), std::make_unique<FloatLiteral>(1.5));
   EXPECT_EQ(expression->type(), DataType::FLOAT);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, isAnInt32OfInt32ColumnAndInt32Null) {
   const auto expression =
      sum(column("int32_column", DataType::INT32), std::make_unique<NullLiteral>(DataType::INT32));
   EXPECT_EQ(expression->type(), DataType::INT32);
   expectDeclaredTypeIsComputedType(*expression);
}

TEST(Arithmetic, printsItsArguments) {
   const auto expression =
      sum(column("int64_column", DataType::INT64), std::make_unique<Int64Literal>(1));
   EXPECT_EQ(expression->toString(), "(int64_column + 1)");
   EXPECT_EQ(expression->freeIUs().size(), 1U);
   EXPECT_EQ(expression->clone()->toString(), expression->toString());
   EXPECT_EQ(expression->nodeCount(), 3U);
}

TEST(Arithmetic, knowsWhichTypesAreNumeric) {
   EXPECT_TRUE(Arithmetic::isNumeric(DataType::INT32));
   EXPECT_TRUE(Arithmetic::isNumeric(DataType::INT64));
   EXPECT_TRUE(Arithmetic::isNumeric(DataType::FLOAT));
   EXPECT_FALSE(Arithmetic::isNumeric(DataType::STRING));
   EXPECT_FALSE(Arithmetic::isNumeric(DataType::DATE32));
   EXPECT_FALSE(Arithmetic::isNumeric(DataType::BOOL));
   EXPECT_FALSE(Arithmetic::isNumeric(DataType::TIMESTAMP));
   EXPECT_FALSE(Arithmetic::isNumeric(DataType::BINARY));
}

TEST(Arithmetic, hasASymbol) {
   EXPECT_EQ(Arithmetic::operationSymbol(Arithmetic::Operation::ADD), "+");
}

}  // namespace
