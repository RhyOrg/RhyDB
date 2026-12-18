#include "rhydb/query_engine/saneql/ast.h"

#include <bit>
#include <cstdint>
#include <limits>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <gtest/gtest.h>

#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/saneql/parse_exception.h"
#include "rhydb/query_engine/saneql/parser.h"
#include "rhydb/query_engine/saneql/standard_library.h"

using rhydb::query_engine::saneql::ParseException;
using rhydb::query_engine::saneql::Parser;
namespace ast = rhydb::query_engine::saneql::ast;

namespace {

bool equalIgnoringLocations(const ast::Expression& left, const ast::Expression& right);

bool equalIgnoringLocations(const ast::ExpressionPtr& left, const ast::ExpressionPtr& right) {
   if (left == nullptr || right == nullptr) {
      return left == nullptr && right == nullptr;
   }
   return equalIgnoringLocations(*left, *right);
}

bool equalIgnoringLocations(
   const std::vector<ast::ExpressionPtr>& left,
   const std::vector<ast::ExpressionPtr>& right
) {
   if (left.size() != right.size()) {
      return false;
   }
   for (size_t i = 0; i < left.size(); ++i) {
      if (!equalIgnoringLocations(left[i], right[i])) {
         return false;
      }
   }
   return true;
}

/// Compares the alternative `left` with the same alternative of `right`.
struct EqualIgnoringLocations {
   const ast::ExpressionVariant& right;

   template <typename T>
   [[nodiscard]] const T& other() const {
      return std::get<T>(right);
   }

   bool operator()(const ast::IntLiteral& left) const {
      return left.value == other<ast::IntLiteral>().value;
   }

   bool operator()(const ast::FloatLiteral& left) const {
      // Bitwise, so that -0.0 differs from 0.0
      return std::bit_cast<uint64_t>(left.value) ==
             std::bit_cast<uint64_t>(other<ast::FloatLiteral>().value);
   }

   bool operator()(const ast::StringLiteral& left) const {
      return left.value == other<ast::StringLiteral>().value;
   }

   bool operator()(const ast::BoolLiteral& left) const {
      return left.value == other<ast::BoolLiteral>().value;
   }

   bool operator()(const ast::NullLiteral& /*unused*/) const { return true; }

   bool operator()(const ast::Identifier& left) const {
      return left.name == other<ast::Identifier>().name;
   }

   bool operator()(const ast::BinaryExpr& left) const {
      const auto& right_expression = other<ast::BinaryExpr>();
      return left.op == right_expression.op &&
             equalIgnoringLocations(left.left, right_expression.left) &&
             equalIgnoringLocations(left.right, right_expression.right);
   }

   bool operator()(const ast::LogicalExpr& left) const {
      const auto& right_expression = other<ast::LogicalExpr>();
      return left.op == right_expression.op &&
             equalIgnoringLocations(left.operands, right_expression.operands);
   }

   bool operator()(const ast::UnaryNotExpr& left) const {
      return equalIgnoringLocations(left.operand, other<ast::UnaryNotExpr>().operand);
   }

   bool operator()(const ast::FunctionCall& left) const {
      const auto& right_call = other<ast::FunctionCall>();
      if (
         left.function_name != right_call.function_name ||
         left.positional_arguments.size() != right_call.positional_arguments.size() ||
         left.named_arguments.size() != right_call.named_arguments.size()
      ) {
         return false;
      }
      for (size_t i = 0; i < left.positional_arguments.size(); ++i) {
         if (!equalIgnoringLocations(
                left.positional_arguments[i].value, right_call.positional_arguments[i].value
             )) {
            return false;
         }
      }
      for (size_t i = 0; i < left.named_arguments.size(); ++i) {
         if (
            left.named_arguments[i].name != right_call.named_arguments[i].name ||
            !equalIgnoringLocations(
               left.named_arguments[i].value, right_call.named_arguments[i].value
            )
         ) {
            return false;
         }
      }
      return true;
   }

   bool operator()(const ast::TypeCast& left) const {
      const auto& right_cast = other<ast::TypeCast>();
      return left.target_type == right_cast.target_type &&
             equalIgnoringLocations(left.operand, right_cast.operand);
   }

   bool operator()(const ast::SetLiteral& left) const {
      return equalIgnoringLocations(left.elements, other<ast::SetLiteral>().elements);
   }

   bool operator()(const ast::RecordLiteral& left) const {
      const auto& right_record = other<ast::RecordLiteral>();
      if (left.fields.size() != right_record.fields.size()) {
         return false;
      }
      for (size_t i = 0; i < left.fields.size(); ++i) {
         if (
            left.fields[i].name != right_record.fields[i].name ||
            !equalIgnoringLocations(left.fields[i].value, right_record.fields[i].value)
         ) {
            return false;
         }
      }
      return true;
   }
};

/// Whether `left` and `right` are the same expression, ignoring source locations
bool equalIgnoringLocations(const ast::Expression& left, const ast::Expression& right) {
   return left.value.index() == right.value.index() &&
          std::visit(EqualIgnoringLocations{right.value}, left.value);
}

bool equalIgnoringLocations(
   const ast::FunctionDefinition& left,
   const ast::FunctionDefinition& right
) {
   if (
      left.name != right.name || left.parameters.size() != right.parameters.size() ||
      !equalIgnoringLocations(left.body, right.body)
   ) {
      return false;
   }
   for (size_t i = 0; i < left.parameters.size(); ++i) {
      if (
         left.parameters[i].name != right.parameters[i].name ||
         left.parameters[i].type != right.parameters[i].type ||
         !equalIgnoringLocations(
            left.parameters[i].default_value, right.parameters[i].default_value
         )
      ) {
         return false;
      }
   }
   return true;
}

bool equalIgnoringLocations(
   const std::vector<ast::FunctionDefinition>& left,
   const std::vector<ast::FunctionDefinition>& right
) {
   if (left.size() != right.size()) {
      return false;
   }
   for (size_t i = 0; i < left.size(); ++i) {
      if (!equalIgnoringLocations(left[i], right[i])) {
         return false;
      }
   }
   return true;
}

std::string printDefinitions(const std::vector<ast::FunctionDefinition>& definitions) {
   std::vector<std::string> printed;
   printed.reserve(definitions.size());
   for (const auto& definition : definitions) {
      printed.push_back(definition.toSource());
   }
   return fmt::format("{}", fmt::join(printed, "\n"));
}

std::string printQuery(std::string_view query) {
   return Parser(query).parse()->toSource();
}

/// Checks that `query` printed parses back to an equal program, which prints the same.
void expectRoundTrip(std::string_view query) {
   SCOPED_TRACE(query);
   const ast::Program parsed = Parser(query).parseProgram();
   const std::string printed = parsed.toSource();
   SCOPED_TRACE(printed);
   const ast::Program reparsed = Parser(printed).parseProgram();
   EXPECT_EQ(reparsed.toSource(), printed);
   EXPECT_TRUE(equalIgnoringLocations(parsed.definitions, reparsed.definitions));
   EXPECT_TRUE(equalIgnoringLocations(parsed.body, reparsed.body));
}

}  // namespace

TEST(AstToSource, printsMethodChains) {
   EXPECT_EQ(
      printQuery("data.filter(country='CH').project({primaryKey, country})"),
      "data.filter(country = 'CH').project({primaryKey, country})"
   );
   EXPECT_EQ(
      printQuery("data.group(by:={}, aggs:={count:=count()})"),
      "data.group(by := {}, aggs := {count := count()})"
   );
   EXPECT_EQ(printQuery("filter(data, true)"), "data.filter(true)");
   EXPECT_EQ(printQuery("a.b"), "a.b()");
   EXPECT_EQ(printQuery("a.concat(b)::int32.hash()"), "a.concat(b)::int32.hash()");
   EXPECT_EQ(printQuery("f(x := 1)"), "f(x := 1)");
}

TEST(AstToSource, printsCallFormForReceiversThatAreNoNameCallOrCast) {
   EXPECT_EQ(printQuery("(1).f()"), "f(1)");
   EXPECT_EQ(printQuery("(-1).f()"), "f(-1)");
   EXPECT_EQ(printQuery("(1.5).f()"), "f(1.5)");
   EXPECT_EQ(printQuery("'hello'.upper()"), "upper('hello')");
   EXPECT_EQ(printQuery("{a}.f()"), "f({a})");
   EXPECT_EQ(printQuery("(a || b).filter(true)"), "filter(a || b, true)");
   EXPECT_EQ(printQuery("(a = b).f()"), "f(a = b)");
   EXPECT_EQ(printQuery("(!a).f()"), "f(!a)");
   EXPECT_EQ(printQuery("1::int.f()"), "1::int.f()");
}

TEST(AstToSource, printsIndexingAsCallOfAt) {
   EXPECT_EQ(printQuery("a[1][2]"), "a.at(1).at(2)");
   EXPECT_EQ(printQuery("'abc'[1]"), "at('abc', 1)");
   EXPECT_EQ(printQuery("a.b()[0]"), "a.b().at(0)");
}

TEST(AstToSource, quotesNamesThatAreNotPlainIdentifiers) {
   EXPECT_EQ(printQuery(R"("a b")"), R"("a b")");
   EXPECT_EQ(printQuery(R"("a ""b""")"), R"("a ""b""")");
   EXPECT_EQ(printQuery(R"("")"), R"("")");
   EXPECT_EQ(printQuery(R"("1a")"), R"("1a")");
   EXPECT_EQ(printQuery(R"("größe")"), R"("größe")");
   EXPECT_EQ(printQuery("_a1"), "_a1");
}

TEST(AstToSource, quotesKeywords) {
   for (const std::string_view keyword : {"true", "false", "null", "let"}) {
      const std::string quoted = ast::quoteIdentifier(keyword);
      EXPECT_EQ(printQuery(quoted), quoted);
   }
}

TEST(AstToSource, quotesNamesOfCallsArgumentsFieldsAndTypes) {
   EXPECT_EQ(printQuery(R"(x."my f"(1))"), R"(x."my f"(1))");
   EXPECT_EQ(printQuery(R"("let"(1))"), R"("let"(1))");
   EXPECT_EQ(printQuery(R"(f(1, "a b" := 2, "null" := 3))"), R"(f(1, "a b" := 2, "null" := 3))");
   EXPECT_EQ(printQuery(R"({"a b" := 1, "true" := 2})"), R"({"a b" := 1, "true" := 2})");
   EXPECT_EQ(printQuery(R"(x::"my type")"), R"(x::"my type")");
}

TEST(AstToSource, quotesStringLiterals) {
   EXPECT_EQ(printQuery("'O''Brien'"), "'O''Brien'");
   EXPECT_EQ(printQuery("''"), "''");
   EXPECT_EQ(printQuery("'a\"b'"), "'a\"b'");
}

TEST(AstToSource, printsNumbers) {
   EXPECT_EQ(printQuery("1"), "1");
   EXPECT_EQ(printQuery("-42"), "-42");
   EXPECT_EQ(printQuery("1.0"), "1.0");
   EXPECT_EQ(printQuery("-1.0"), "-1.0");
   EXPECT_EQ(printQuery("-0.0"), "-0.0");
   EXPECT_EQ(printQuery("3.14"), "3.14");
   EXPECT_EQ(printQuery("9.0E-4"), "0.0009");
   EXPECT_EQ(printQuery("1e20"), "1e+20");
   EXPECT_EQ(printQuery("-1e-300"), "-1e-300");
   EXPECT_EQ(printQuery("0.1"), "0.1");
   EXPECT_EQ(printQuery("9223372036854775807"), "9223372036854775807");
   EXPECT_EQ(printQuery("-9223372036854775808"), "-9223372036854775808");
   EXPECT_EQ(
      std::get<ast::IntLiteral>(Parser("-9223372036854775808").parse()->value).value,
      std::numeric_limits<int64_t>::min()
   );
}

TEST(AstToSource, refusesFloatsThatCannotBeWrittenAsLiterals) {
   const auto infinity =
      ast::makeExpr(ast::FloatLiteral{std::numeric_limits<double>::infinity()}, {});
   EXPECT_THROW(std::ignore = infinity->toSource(), rhydb::query_engine::IllegalQueryException);
   const auto nan = ast::makeExpr(ast::FloatLiteral{std::numeric_limits<double>::quiet_NaN()}, {});
   EXPECT_THROW(std::ignore = nan->toSource(), rhydb::query_engine::IllegalQueryException);
}

TEST(AstToSource, printsCasts) {
   EXPECT_EQ(printQuery("-1::float"), "-1::float");
   EXPECT_EQ(printQuery("1.5::float"), "1.5::float");
   EXPECT_EQ(printQuery("'2020-01-01'::date"), "'2020-01-01'::date");
   EXPECT_EQ(printQuery("a::t1::t2"), "a::t1::t2");
   EXPECT_EQ(printQuery("(a = b)::int"), "(a = b)::int");
   EXPECT_EQ(printQuery("(a && b)::int"), "(a && b)::int");
   EXPECT_EQ(printQuery("(!a)::int"), "(!a)::int");
   EXPECT_EQ(printQuery("{1, 2}::t"), "{1, 2}::t");
   EXPECT_EQ(printQuery("null::int"), "null::int");
}

TEST(AstToSource, printsSetsAndRecords) {
   EXPECT_EQ(printQuery("{}"), "{}");
   EXPECT_EQ(printQuery("{a,b}"), "{a, b}");
   EXPECT_EQ(printQuery("{x:=1}"), "{x := 1}");
   EXPECT_EQ(printQuery("{a := {b := {}}}"), "{a := {b := {}}}");
   EXPECT_EQ(printQuery("{a = 1 || b, !c}"), "{a = 1 || b, !c}");
}

TEST(AstToSource, printsLogicalExpressionsWithMinimalParentheses) {
   EXPECT_EQ(printQuery("a = 1 && b = 2 || c = 3"), "a = 1 && b = 2 || c = 3");
   EXPECT_EQ(printQuery("(a || b) && c"), "(a || b) && c");
   EXPECT_EQ(printQuery("(a || b) && (c || d) && e"), "(a || b) && (c || d) && e");
   EXPECT_EQ(printQuery("((a && b)) || c"), "a && b || c");
   EXPECT_EQ(printQuery("a && (b && c)"), "a && b && c");
   EXPECT_EQ(printQuery("!active"), "!active");
   EXPECT_EQ(printQuery("!!(age > -1)"), "!!age > -1");
   EXPECT_EQ(printQuery("!a = b"), "!a = b");
   EXPECT_EQ(printQuery("!(a = b)"), "!a = b");
   EXPECT_EQ(printQuery("!(a || b)"), "!(a || b)");
   EXPECT_EQ(printQuery("!(a && b) || !c"), "!(a && b) || !c");
   EXPECT_EQ(printQuery("(a = b) = c"), "(a = b) = c");
   EXPECT_EQ(printQuery("f(x:=(a && b))"), "f(x := a && b)");
}

TEST(AstToSource, printsAdditionsAsInfix) {
   EXPECT_EQ(printQuery("a+b"), "a + b");
   EXPECT_EQ(printQuery("\"+\"(a, b)"), "a + b");
   EXPECT_EQ(printQuery("a.\"+\"(b)"), "a + b");
   EXPECT_EQ(printQuery("1 + 2"), "1 + 2");
   EXPECT_EQ(printQuery("a + -1"), "a + -1");
   EXPECT_EQ(printQuery("-1.5 + a"), "-1.5 + a");
   EXPECT_EQ(printQuery("'x' + null"), "'x' + null");
}

TEST(AstToSource, parenthesizesAdditionsOnlyOnTheRight) {
   EXPECT_EQ(printQuery("a + b + c"), "a + b + c");
   EXPECT_EQ(printQuery("(a + b) + c"), "a + b + c");
   EXPECT_EQ(printQuery("a + (b + c)"), "a + (b + c)");
   EXPECT_EQ(printQuery("a + (b + c) + d"), "a + (b + c) + d");
   EXPECT_EQ(printQuery("(a + b) + (c + d)"), "a + b + (c + d)");
   EXPECT_EQ(printQuery("\"+\"(a, \"+\"(b, c))"), "a + (b + c)");
}

TEST(AstToSource, printsAdditionsAmongOtherOperators) {
   EXPECT_EQ(printQuery("a + b > c"), "a + b > c");
   EXPECT_EQ(printQuery("a > b + c"), "a > b + c");
   EXPECT_EQ(printQuery("a + b = c + d"), "a + b = c + d");
   EXPECT_EQ(printQuery("(a > b) + c"), "(a > b) + c");
   EXPECT_EQ(printQuery("a + (b > c)"), "a + (b > c)");
   EXPECT_EQ(printQuery("(a && b) + c"), "(a && b) + c");
   EXPECT_EQ(printQuery("a + (b || c)"), "a + (b || c)");
   EXPECT_EQ(printQuery("a + b > c && d || e + 1 = f"), "a + b > c && d || e + 1 = f");
   EXPECT_EQ(printQuery("!a + b"), "!a + b");
   EXPECT_EQ(printQuery("(!a) + b"), "(!a) + b");
   EXPECT_EQ(printQuery("!(a + b > c)"), "!a + b > c");
   EXPECT_EQ(printQuery("a + b::int64"), "a + b::int64");
   EXPECT_EQ(printQuery("(a + b)::int64"), "(a + b)::int64");
   EXPECT_EQ(printQuery("a + b.f()"), "a + b.f()");
   EXPECT_EQ(printQuery("a.f() + b"), "a.f() + b");
   EXPECT_EQ(printQuery("(a + b).f()"), "f(a + b)");
   EXPECT_EQ(printQuery("(a + b)::int.f()"), "(a + b)::int.f()");
   EXPECT_EQ(printQuery("f(a + b, c)"), "f(a + b, c)");
   EXPECT_EQ(printQuery("f(a + 1, x := b + c)"), "f(a + 1, x := b + c)");
   EXPECT_EQ(printQuery("a[b + 1]"), "a.at(b + 1)");
   EXPECT_EQ(printQuery("(a + b)[1]"), "at(a + b, 1)");
   EXPECT_EQ(printQuery("{a + 1, b + c}"), "{a + 1, b + c}");
   EXPECT_EQ(printQuery("{x := a + 1, y := b + c}"), "{x := a + 1, y := b + c}");
}

TEST(AstToSource, printsCallsOfPlusThatAreNoAdditionsAsCalls) {
   EXPECT_EQ(printQuery("\"+\"(a)"), "a.\"+\"()");
   EXPECT_EQ(printQuery("\"+\"(a, b, c)"), "a.\"+\"(b, c)");
   EXPECT_EQ(printQuery("\"+\"(a, x := b)"), "a.\"+\"(x := b)");
   EXPECT_EQ(printQuery("\"+\"()"), "\"+\"()");
   EXPECT_EQ(printQuery("\"+\"(1, 2, 3)"), "\"+\"(1, 2, 3)");
}

TEST(AstToSource, roundTripsAdditionChainsUpToTheNestingLimit) {
   std::string query = "x";
   while (true) {
      std::string longer = query + " + x";
      try {
         std::ignore = Parser(longer).parse();
      } catch (const ParseException&) {
         break;
      }
      query = std::move(longer);
   }
   ASSERT_GE(query.size(), 100);
   expectRoundTrip(query);
}

TEST(AstToSource, roundTripsNegationsUpToTheNestingLimit) {
   // Every `!` is a nesting level of the parser, as is every pair of parentheses, so the printed
   // form must not add parentheses around nested negations
   std::string query = "x";
   while (true) {
      std::string deeper = "!" + query;
      try {
         std::ignore = Parser(deeper).parse();
      } catch (const ParseException&) {
         break;
      }
      query = std::move(deeper);
   }
   ASSERT_GE(query.size(), 60);
   expectRoundTrip(query);
}

TEST(AstToSource, parenthesizesNestedChainsOfTheSameOperator) {
   // The parser never produces these, as it flattens them
   std::vector<ast::ExpressionPtr> inner;
   inner.push_back(ast::makeExpr(ast::Identifier{"a"}, {}));
   inner.push_back(ast::makeExpr(ast::Identifier{"b"}, {}));
   std::vector<ast::ExpressionPtr> outer;
   outer.push_back(
      ast::makeExpr(ast::LogicalExpr{.op = ast::LogicalOp::OR, .operands = std::move(inner)}, {})
   );
   outer.push_back(ast::makeExpr(ast::Identifier{"c"}, {}));
   const auto expression =
      ast::makeExpr(ast::LogicalExpr{.op = ast::LogicalOp::OR, .operands = std::move(outer)}, {});
   EXPECT_EQ(expression->toSource(), "(a || b) || c");
}

TEST(AstToSource, printsDefinitionsAndPrograms) {
   const auto program = Parser(
                           "let since := '2021-01-01'::date,"
                           "let frequent(t table, c symbol, \"min imum\" scalar := -1.0, "
                           "p expression := a && b) := t.group(by := {c}, aggs := {n := count()})"
                           ".filter(n > \"min imum\"),"
                           "data.frequent(country, \"min imum\" := 100)"
   )
                           .parseProgram();
   EXPECT_EQ(program.definitions.at(0).toSource(), "let since := '2021-01-01'::date,");
   EXPECT_EQ(
      program.definitions.at(1).toSource(),
      "let frequent(t table, c symbol, \"min imum\" scalar := -1.0, p expression := a && b) := "
      "t.group(by := {c}, aggs := {n := count()}).filter(n > \"min imum\"),"
   );
   EXPECT_EQ(
      program.toSource(),
      "let since := '2021-01-01'::date,\n"
      "let frequent(t table, c symbol, \"min imum\" scalar := -1.0, p expression := a && b) := "
      "t.group(by := {c}, aggs := {n := count()}).filter(n > \"min imum\"),\n"
      "data.frequent(country, \"min imum\" := 100)"
   );
   EXPECT_EQ(
      Parser(R"(let "true"("x y" table) := 1,)").parseDefinitions().at(0).toSource(),
      R"(let "true"("x y" table) := 1,)"
   );
}

TEST(AstToSource, roundTripsTheStandardLibrary) {
   const auto files = rhydb::query_engine::saneql::standardLibraryFiles();
   ASSERT_FALSE(files.empty());
   for (const auto& file : files) {
      SCOPED_TRACE(file.name);
      const auto definitions = Parser(file.source).parseDefinitions();
      ASSERT_FALSE(definitions.empty());
      const std::string printed = printDefinitions(definitions);
      SCOPED_TRACE(printed);
      const auto reparsed = Parser(printed).parseDefinitions();
      EXPECT_EQ(printDefinitions(reparsed), printed);
      EXPECT_TRUE(equalIgnoringLocations(definitions, reparsed));
   }
}

TEST(AstToSource, roundTripsRepresentativeQueries) {
   const std::vector<std::string_view> queries = {
      // Literals, names and operators
      "data",
      "42",
      "-42",
      "3.14",
      "-3.14",
      "-9.0E-4",
      "1e-5",
      "1.0",
      "-0.0",
      "123456789.0",
      "0.30000000000000004",
      "1.7976931348623157e308",
      "5e-324",
      "9223372036854775807",
      "-9223372036854775808",
      "true",
      "false",
      "null",
      "'O''Brien'",
      "'größe ''ä'' \"x\"'",
      R"("a ""b""")",
      R"("true")",
      R"("null"."let"("false" := "true"))",
      "(((a)))",
      "a = 1 && b = 2",
      "a = 1 || b = 2 || c = 3 || d = 4",
      "a = 1 && b = 2 || c = 3",
      "(a || b) && (c || d) && e",
      "(a || b) || (c || d) || e",
      "!active",
      "!!(age > -1)",
      "!(a && b) || !(c || d) && !e",
      "!a = b",
      "age > -1",
      "a + b",
      "a + b + c",
      "a + (b + c)",
      "(a + b) + (c + d) + e",
      "a + b > c",
      "a > b + c && d + 1 <= e",
      "(a > b) + c",
      "!(a + b > c)",
      "a + -1 + 1.5",
      "a + b::int64",
      "(a + b)::int64 + c",
      "a.f() + b[1] + c.g(d + 1)",
      "(a + b).f(c + d)",
      "f(a + b, x := c + d)",
      "\"+\"(a, b, c)",
      "\"+\"(a)",
      "data.map({y := x + 1, z := (x + y)::float}).filter(y + z > 3)",
      "age >= 18",
      "age < 30",
      "age <= 30",
      "country <> 'USA'",
      "-1 = a",
      "a::int32 = 3",
      "a::t1::t2",
      "-1::float",
      "-1.5::float.f()",
      "(a = b)::int",
      "'2020-01-01'::date",
      "a[3]",
      "a[1][2]",
      "a.b()[0]",
      "'abc'[1 = 1]",
      "{}",
      "{a}",
      "{'USA', 'Germany', 'France'}",
      "{a := {}, b := {c := {1, -2.5, null}}}",
      "f(1)",
      "f(1, x:=2)",
      "f(x:=(a && b))",
      "test(1, \"x(1)\" := false)",
      "(1).f()",
      "(-1).f(-2)",
      "(a || b).filter(true)",
      "'hello'.upper()",
      "{a}.f()",
      "a.concat(b)::int32",
      "a.f(x:=1)",
      "a.b",
      "table({{a:=1,b:=2},{3,4}})",
      // Queries
      "country.in({'USA', 'Germany'})",
      "date_submitted.between('2020-01-01'::date, '2023-12-31'::date)",
      "hasMutation(position:=1000, sequenceName:='segment1')",
      "data.filter(completeness <= 9.0E-4 && 1e-5 < completeness)",
      "data.filter(country = 'USA' && age > 30).group(by:={}, aggs:={count:=count()})",
      "data.filter(country = 'USA').limit(100)",
      "data.filter(id.between(null, null))",
      "data.group(by:={country, pango_lineage}, aggs:={count:=count()})",
      "data.group(by:={country}, aggs:={count:=count(), total_age:=sum(age)})",
      "data.group(by:={}, aggs:={youngest:=min(age), oldest:=max(age)})",
      "data.group(by:={S[10], S[11], S[12]}, aggs:={count:=count()})",
      "data.group(by:={country, date.isoWeek()}, aggs:={count:=count()})",
      "data.group({date.isoWeek(), isoWeek(date)}, {n:=count()})",
      "data.project({primary_key, country, date, pango_lineage, qc_value})",
      "data.projectout({date, qc_value})",
      "data.map({x := 3, label := 'cohort A', active := true, copy := country})",
      "data.map({second_char := primary_key[2]})",
      "data.map({h := 5::int32.hash()})",
      "data.map({w := '2026-03-17'::date.isoWeek()})",
      "data.map({full_name := concat(concat(first_name, ' '), last_name)})",
      "data.map({greeting := 'Hi '.concat(first_name)})",
      "data.order(by:={count.desc(), pango_lineage})",
      "data.order(by:={asc(date), desc(age)})",
      "data.order(by:={primary_key}).offset(10).limit(10)",
      "data.order(by:={date}).withOrdinality(as:=row_number)",
      "data.withOrdinality(as:=row).map({h := row.hash()}).order(by:={h})",
      "data.randomize(seed:=42)",
      "data.filter(pango_lineage = 'B.1.1.7').mutations(minProportion:=0.05)",
      "data.mutations(minProportion:=0.9, sequenceNames:={main, S})",
      "data.aminoAcidMutations(minProportion:=0.3, sequenceNames:={S})",
      "data.insertions(sequenceNames:={main})",
      "data.filter(country = 'Germany').mostRecentCommonAncestor('usherTree')",
      "data.filter(main[100] = 'A')",
      "data.filter(sequence_text.in(reference('main')))",
      "data.filter(country.in(data.filter(region = 'Asia').project({country})))",
      "data.map({sameCountry := country.is(origin_country)})",
      "data.update({age := 42}, where := primaryKey = 'key1')",
      "data.delete(where := age.isNull())",
      "data.filter(country='CH').group(by:={age}, aggs:={count:=count()}).schema()",
      "unionAll(data.project({primaryKey}), data.map({pk := primaryKey}).project({pk}))",
   };
   for (const auto query : queries) {
      expectRoundTrip(query);
   }
}

TEST(AstToSource, roundTripsRepresentativePrograms) {
   const std::vector<std::string_view> programs = {
      R"(let since := '2021-01-01'::date,
let recent(t table) := t.filter(date >= since),
let inCountries(c expression) := c.in({'Germany', 'Switzerland'}),
data.recent().filter(country.inCountries()))",
      R"(let frequent(t table, c symbol, minimum scalar := 1) :=
   t.group(by := {c}, aggs := {n := count()}).filter(n > minimum).projectout({n}),
data.frequent(country, minimum := 100))",
      R"(let pango := lineageEdges(pango_lineage, pango_lineage_aliases),
data.filter(pango_lineage.in(pango.cladeOf('B.1.1.7'))))",
      R"(let "my view"("a b" scalar := -1.5e-7, f expression := !x || y) := {1},
"my view"(f := a < b))",
   };
   for (const auto program : programs) {
      expectRoundTrip(program);
   }
}
