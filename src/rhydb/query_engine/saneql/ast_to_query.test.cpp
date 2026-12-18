#include "rhydb/query_engine/saneql/ast_to_query.h"

#include <algorithm>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/operators/aggregate_node.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/query_engine/saneql/parser.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/column/dictionary_encoded_column.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::saneql::convertToFilter;
using rhydb::query_engine::saneql::Parser;
using rhydb::query_engine::saneql::QueryContext;
namespace ast = rhydb::query_engine::saneql::ast;

namespace {

using rhydb::storage::Tables;

auto parseAndConvertToQueryTree(std::string_view query, const Tables& tables) {
   return rhydb::query_engine::saneql::parseAndConvertToQueryTree(
      query, QueryContext{.catalog = Catalog::fromTables(tables)}
   );
}

auto parseFilter(
   std::string_view query,
   const std::vector<rhydb::schema::ColumnIdentifier>& schema = {}
) {
   return convertToFilter(
      *Parser(query).parse(), schema, QueryContext{.catalog = Catalog::fromTables(Tables{})}
   );
}

// Schema exposing a nucleotide sequence column, so that the sequence leaf expressions can
// resolve their sequence name against the input schema at parse time.
const std::vector<rhydb::schema::ColumnIdentifier> SEQUENCE_SCHEMA{
   {.name = "segment1", .type = rhydb::schema::DataType::nucleotideSequence(100)},
};

Tables makeTablesWithDefault() {
   using rhydb::schema::ColumnIdentifier;
   using rhydb::schema::DataType;
   using rhydb::storage::column::ColumnMetadata;
   using rhydb::storage::column::StringColumnMetadata;

   ColumnIdentifier primary_key{.name = "id", .type = DataType::STRING};
   ColumnIdentifier date_column{.name = "date", .type = DataType::DATE32};
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> col_meta{
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
      {date_column, std::make_shared<ColumnMetadata>(date_column.name)},
   };
   auto schema = std::make_shared<rhydb::schema::TableSchema>(std::move(col_meta), primary_key);
   Tables tables;
   const rhydb::schema::TableName table_name("data");
   tables[table_name] = std::make_shared<rhydb::storage::Table>(table_name, schema);
   return tables;
}

/// A table whose `lineage` column is dictionary-encoded, next to the plain string `id` column.
Tables makeTablesWithDictionaryEncodedColumn() {
   using rhydb::schema::ColumnIdentifier;
   using rhydb::schema::DataType;
   using rhydb::schema::DictionaryType;
   using rhydb::storage::column::ColumnMetadata;
   using rhydb::storage::column::StringColumnMetadata;

   ColumnIdentifier primary_key{.name = "id", .type = DataType::STRING};
   ColumnIdentifier lineage_column{
      .name = "lineage",
      .type = DictionaryType::STRING,
   };
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> col_meta{
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
      {lineage_column, std::make_shared<ColumnMetadata>(lineage_column.name)},
   };
   auto schema = std::make_shared<rhydb::schema::TableSchema>(std::move(col_meta), primary_key);
   Tables tables;
   const rhydb::schema::TableName table_name("data");
   tables[table_name] = std::make_shared<rhydb::storage::Table>(table_name, schema);
   return tables;
}

// --- between ---

TEST(AstToQuery, nullFromAndTo) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.filter(id.between(null, null))", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "Could not infer type of between expression. From-value or to-value "
         "needs to be a typed non-null value, got from: 'null' to: 'null'"
      ))
   );
}

// --- nucleotideEquals ---

TEST(AstToQueryNucleotideEquals, multiCharSymbolThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter("nucleotideEquals(position:=1, symbol:='ZZ', sequenceName:='segment1')");
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("nucleotideEquals() symbol must be a single character")
      )
   );
}

TEST(AstToQueryNucleotideEquals, invalidSymbolThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideEquals(position:=1, symbol:='Q', sequenceName:='segment1')", SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("nucleotideEquals() invalid symbol 'Q'")
      )
   );
}

// --- lineage ---

TEST(AstToQueryLineage, invalidRecombinantFollowingModeThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("lineage(clade, 'XBB', recombinantFollowingMode:='badMode')"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("invalid recombinantFollowingMode: 'badMode'")
      )
   );
}

// --- nucleotideMutationProfile ---

TEST(AstToQueryMutationProfile, mutationsNotSetLiteralThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', mutations:='ACGT')",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "The 'mutations' argument of a Nucleotide MutationProfile expression must be a set "
         "literal"
      ))
   );
}

TEST(AstToQueryMutationProfile, mutationRecordPositionZeroThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={{position:=0, symbol:='A'}})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("value 0 is not allowed"))
   );
}

TEST(AstToQueryMutationProfile, mutationRecordMissingPositionThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={{symbol:='A'}})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("must have a 'position' field"))
   );
}

TEST(AstToQueryMutationProfile, mutationRecordMissingSymbolThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={{position:=1}})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("must have a 'symbol' field"))
   );
}

TEST(AstToQueryMutationProfile, mutationRecordMultiCharSymbolThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={{position:=1, symbol:='AB'}})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("must be a single character"))
   );
}

TEST(AstToQueryMutationProfile, mutationRecordInvalidSymbolThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={{position:=1, symbol:='Q'}})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("Invalid Nucleotide symbol 'Q' in MutationProfile")
      )
   );
}

TEST(AstToQueryMutationProfile, mutationListElementNotRecordThrows) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "nucleotideMutationProfile(distance:=1, sequenceName:='segment1', "
            "mutations:={'A123T'})",
            SEQUENCE_SCHEMA
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("must be a record literal with 'position' and 'symbol' fields")
      )
   );
}

// --- convertToFilter ---

TEST(AstToQueryConvertToFilter, unknownScalarFunctionThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("unknownFunc(1)"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("unknown scalar function 'unknownFunc'")
      )
   );
}

TEST(AstToQueryConvertToFilter, unsupportedExpressionTypeThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("42"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("unsupported expression type in filter context")
      )
   );
}

TEST(AstToQueryConvertToFilter, booleanColumnReferenceBuildsFieldRef) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "isHuman", .type = rhydb::schema::DataType::BOOL},
   };
   EXPECT_EQ(parseFilter("isHuman", schema)->toString(), "isHuman");
}

TEST(AstToQueryConvertToFilter, unknownColumnReferenceThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("missing"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("filter references unknown column 'missing'")
      )
   );
}

// --- integer comparisons ---

TEST(AstToQueryIntComparison, lessThanBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_EQ(parseFilter("age < 5", schema)->toString(), "age < 5");
}

TEST(AstToQueryIntComparison, greaterThanBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_EQ(parseFilter("age > 5", schema)->toString(), "age > 5");
}

// --- chains of && and || ---

TEST(AstToQueryChain, convertsChainOfOrsToSingleOr) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "country", .type = rhydb::schema::DataType::STRING},
   };
   EXPECT_EQ(
      parseFilter(
         "country = 'a' || (country = 'b' || country = 'c') || country = 'd' || country = 'e'",
         schema
      )
         ->toString(),
      "Or(country = 'a' | country = 'b' | country = 'c' | country = 'd' | country = 'e')"
   );
}

TEST(AstToQueryChain, doesNotMergeAndIntoOr) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "country", .type = rhydb::schema::DataType::STRING},
   };
   EXPECT_EQ(
      parseFilter("country = 'a' || country = 'b' && country = 'c' && country = 'd'", schema)
         ->toString(),
      "Or(country = 'a' | And(country = 'b' & country = 'c' & country = 'd'))"
   );
}

TEST(AstToQueryChain, convertsLongChainOfOrsToSingleOr) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "accession", .type = rhydb::schema::DataType::STRING},
   };
   std::string query = "accession = 'a0'";
   for (size_t i = 1; i < 100'000; ++i) {
      query += " || accession = 'a" + std::to_string(i) + "'";
   }
   EXPECT_THAT(
      parseFilter(query, schema)->toString(),
      ::testing::AllOf(
         ::testing::StartsWith("Or(accession = 'a0' | accession = 'a1' | "),
         ::testing::EndsWith(" | ... (99990 more))")
      )
   );
}

// --- float comparisons ---

TEST(AstToQueryFloatComparison, lessEqualBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::FLOAT},
   };
   EXPECT_EQ(parseFilter("age <= 5.0", schema)->toString(), "age <= 5");
}

TEST(AstToQueryFloatComparison, greaterThanBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::FLOAT},
   };
   EXPECT_EQ(parseFilter("age > 5.0", schema)->toString(), "age > 5");
}

// --- date comparisons ---

TEST(AstToQueryDateComparison, lessThanBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "date", .type = rhydb::schema::DataType::DATE32},
   };
   EXPECT_EQ(parseFilter("date < '2020-01-01'::date", schema)->toString(), "date < '2020-01-01'");
}

TEST(AstToQueryDateComparison, greaterThanBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "date", .type = rhydb::schema::DataType::DATE32},
   };
   EXPECT_EQ(parseFilter("date > '2020-01-01'::date", schema)->toString(), "date > '2020-01-01'");
}

// --- convertBinaryExprToFilter ---

TEST(AstToQueryBinaryExpr, unsupportedValueTypeThrows) {
   // `a` is in the schema so that the right operand is the only invalid one and the
   // assertion cannot be satisfied by an error about the left side.
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "a", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_THAT(
      [&]() { (void)parseFilter("a = {1, 2}", schema); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the right side of a comparison must be a literal value")
      )
   );
}

// Operands are converted in source order, so when both are invalid the leftmost one is
// reported. Pinning this keeps the diagnostic from depending on the compiler's choice of
// function-argument evaluation order.
TEST(AstToQueryBinaryExpr, bothOperandsInvalidReportsLeftOperand) {
   EXPECT_THAT(
      []() { (void)parseFilter("a = {1, 2}"); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the left side of a comparison references unknown column 'a'")
      )
   );
}

// Equality is converted exactly like the ordering operators: both sides go through
// convertToScalar and a missing column reference is only caught later, when
// Comparison::compile looks for the column.

TEST(AstToQueryBinaryExpr, equalsNoIdentifierBuildsComparison) {
   EXPECT_EQ(parseFilter("'a' = 'b'")->toString(), "'a' = 'b'");
}

TEST(AstToQueryBinaryExpr, notEqualsNoIdentifierBuildsComparison) {
   EXPECT_EQ(parseFilter("'a' <> 'b'")->toString(), "'a' <> 'b'");
}

// `null` is not a comparable value for any operator, so it is rejected while
// converting the operand rather than being turned into a null test. Callers are
// expected to use isNull() / isNotNull() instead.

TEST(AstToQueryBinaryExpr, equalsNullThrows) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_THAT(
      [&]() { (void)parseFilter("age = null", schema); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the right side of a comparison must be a literal value")
      )
   );
}

TEST(AstToQueryBinaryExpr, nullOnLeftThrows) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_THAT(
      [&]() { (void)parseFilter("null = age", schema); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the left side of a comparison must be a literal value")
      )
   );
}

TEST(AstToQueryBinaryExpr, notEqualsNullThrows) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_THAT(
      [&]() { (void)parseFilter("age <> null", schema); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the right side of a comparison must be a literal value")
      )
   );
}

TEST(AstToQueryBinaryExpr, orderingAgainstNullThrows) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_THAT(
      [&]() { (void)parseFilter("age < null", schema); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("the right side of a comparison must be a literal value")
      )
   );
}

TEST(AstToQueryBinaryExpr, equalsIdentifierOnRightBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   EXPECT_EQ(parseFilter("30 = age", schema)->toString(), "30 = age");
}

TEST(AstToQueryBinaryExpr, comparisonIdentifierOnRightBuildsComparison) {
   const std::vector<rhydb::schema::ColumnIdentifier> schema{
      {.name = "age", .type = rhydb::schema::DataType::INT32},
   };
   // Operands keep their written order; Comparison::compile flips the comparator when
   // the column is on the right, so `1 < age` stays `1 < age` at this stage.
   EXPECT_EQ(parseFilter("1 < age", schema)->toString(), "1 < age");
}

TEST(AstToQueryBinaryExpr, comparisonNoIdentifierBuildsComparison) {
   // A comparison without a column reference is not rejected at conversion time;
   // Comparison::compile catches the missing column later
   EXPECT_EQ(parseFilter("1 < 2")->toString(), "1 < 2");
}

TEST(AstToQueryBinaryExpr, unhandledBinaryOpThrows) {
   // All 6 BinaryOp enum values are handled in convertBinaryExprToFilter; the throw
   // after the switch is a defensive guard reachable only via an out-of-range op value.
   auto expr = ast::makeExpr(
      ast::BinaryExpr{
         .op = static_cast<ast::BinaryOp>(99),
         .left = ast::makeExpr(ast::Identifier{"a"}, {}),
         .right = ast::makeExpr(ast::IntLiteral{1}, {}),
      },
      {}
   );
   EXPECT_THAT(
      [&]() {
         (void)convertToFilter(*expr, {}, QueryContext{.catalog = Catalog::fromTables(Tables{})});
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("unhandled binary operator"))
   );
}

// --- group ---

TEST(AstToQueryGroupBy, aggregatesNotRecordLiteralThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() {
         (void)parseAndConvertToQueryTree("data.group(by:={}, aggs:='not_a_record')", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("group aggs must be a record literal like {count:=count()}")
      )
   );
}

TEST(AstToQueryGroupBy, aggregateDefNotFunctionCallThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.group(by:={}, aggs:={n:=42})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("aggregate definition 'n' must be a function call")
      )
   );
}

TEST(AstToQueryGroupBy, unknownAggregateFunctionThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.group(by:={}, aggs:={n:=avg()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("unknown aggregate function 'avg'. Valid functions: count, sum")
      )
   );
}

TEST(AstToQueryGroupBy, fieldNotInSchemaThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "data.group(by:={nonexistent}, aggs:={n:=count()})", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("group field 'nonexistent' references unknown column 'nonexistent'")
      )
   );
}

TEST(AstToQueryGroupBy, acceptsNamedByAndAggs) {
   auto tables = makeTablesWithDefault();
   const auto query_tree =
      parseAndConvertToQueryTree("data.group(aggs:={n:=count()}, by:={date})", tables);
   std::vector<std::string> column_names;
   for (const auto& col : query_tree->getOutputSchema()) {
      column_names.push_back(col.name);
   }
   EXPECT_THAT(column_names, ::testing::UnorderedElementsAre("date", "n"));
}

TEST(AstToQueryGroupBy, acceptsPositionalByAndAggs) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.group({date}, {n:=count()})", tables);
   std::vector<std::string> column_names;
   for (const auto& col : query_tree->getOutputSchema()) {
      column_names.push_back(col.name);
   }
   EXPECT_THAT(column_names, ::testing::UnorderedElementsAre("date", "n"));
}

TEST(AstToQueryGroupBy, missingAggsThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.group(by:={date})", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("group() requires argument 'aggs'"))
   );
}

TEST(AstToQueryGroupBy, aggregatesInByPositionThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.group({n:=count()}, {date})", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "group by must be a set of scalar expressions like {pango_lineage, S[10]} (or {} for "
         "no grouping), aggregates go into aggs, e.g. group(by:={}, aggs:={count:=count()})"
      ))
   );
}

TEST(AstToQueryGroupBy, byIsComputedByMapBelowTheAggregate) {
   auto tables = makeTablesWithDefault();
   const auto query_tree =
      parseAndConvertToQueryTree("data.group({date, date.isoWeek()}, {n:=count()})", tables);
   std::vector<std::string> column_names;
   for (const auto& col : query_tree->getOutputSchema()) {
      column_names.push_back(col.name);
   }
   EXPECT_THAT(column_names, ::testing::UnorderedElementsAre("date", "isoWeek(date)", "n"));
   const auto* aggregate =
      dynamic_cast<const rhydb::query_engine::operators::AggregateNode*>(query_tree.get());
   ASSERT_NE(aggregate, nullptr);
   const auto* map =
      dynamic_cast<const rhydb::query_engine::operators::MapNode*>(aggregate->child.get());
   ASSERT_NE(map, nullptr);
   ASSERT_EQ(map->assignments.size(), 2);
   EXPECT_EQ(map->assignments[0].output_column.name, "date");
   EXPECT_EQ(map->assignments[1].output_column.name, "isoWeek(date)");
}

TEST(AstToQueryGroupBy, duplicateScalarExpressionInByThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() {
         (void)parseAndConvertToQueryTree(
            "data.group({date.isoWeek(), isoWeek(date)}, {n:=count()})", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("group field 'isoWeek(date)' is given more than once")
      )
   );
}

TEST(AstToQueryGroupBy, invalidScalarExpressionInByThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() {
         (void)parseAndConvertToQueryTree("data.group({nope.isoWeek()}, {n:=count()})", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("isoWeek() input references unknown column 'nope'")
      )
   );
}

// --- projectout ---

TEST(AstToQueryProjectout, acceptsNamedRemove) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.projectout(remove:={date})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   ASSERT_EQ(output_schema.size(), 1);
   EXPECT_EQ(output_schema[0].name, "id");
}

TEST(AstToQueryProjectout, oldFieldsParameterNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.projectout(fields:={date})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("projectout() received unknown argument 'fields'")
      )
   );
}

// --- project ---

TEST(AstToQueryProject, acceptsNamedExpressions) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.project(expressions:={date})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   ASSERT_EQ(output_schema.size(), 1);
   EXPECT_EQ(output_schema[0].name, "date");
}

TEST(AstToQueryProject, oldFieldsParameterNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.project(fields:={date})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("project() received unknown argument 'fields'")
      )
   );
}

TEST(AstToQueryProject, fieldNotInSchemaThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.project(nonexistent)", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "project field 'nonexistent' is not present in the input's output schema"
      ))
   );
}

// --- map ---

TEST(AstToQueryMap, expressionsNotRecordLiteralThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map(id)", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("map() expects a record of assignments like {x := 3, y := age}")
      )
   );
}

TEST(AstToQueryMap, emptyBracesAreNotARecordLiteral) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("map() expects a record of assignments like {x := 3, y := age}")
      )
   );
}

TEST(AstToQueryMap, fieldReferenceResolvesToColumn) {
   auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({x := id})", tables));
}

TEST(AstToQueryMap, fieldReferenceToUnknownColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({x := nope})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("map() field 'x' references unknown column 'nope'")
      )
   );
}

TEST(AstToQueryMap, unsupportedValueThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({x := count()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("map() field 'x' references unknown scalar function 'count'")
      )
   );
}

TEST(AstToQueryMap, atResolvesToCharacterOfColumn) {
   auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({c := id.at(2)})", tables));
}

TEST(AstToQueryMap, atAcceptsAnyScalarInput) {
   auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({c := 'abc'.at(2)})", tables));
   EXPECT_NO_THROW(
      (void)parseAndConvertToQueryTree("data.map({c := date.isoWeek().at(1)})", tables)
   );
}

TEST(AstToQueryMap, atAcceptsDictionaryEncodedColumn) {
   auto tables = makeTablesWithDictionaryEncodedColumn();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({c := lineage.at(1)})", tables));
}

TEST(AstToQueryMap, atOnNonStringInputThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({c := date.at(1)})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("at(): the input date must be a string, but is of type DATE32")
      )
   );
}

TEST(AstToQueryMap, atOnUnknownColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({c := nope.at(2)})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("at() input references unknown column 'nope'")
      )
   );
}

TEST(AstToQueryMap, atWithPositionZeroThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({c := id.at(0)})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("at(): the field 'position' is 1-indexed. Value of 0 not allowed.")
      )
   );
}

TEST(AstToQueryMap, isoWeekResolvesToWeekOfDateColumn) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.map({w := date.isoWeek()})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   const auto found =
      std::ranges::find_if(output_schema, [](const auto& col) { return col.name == "w"; });
   ASSERT_NE(found, output_schema.end());
   EXPECT_EQ(found->type, rhydb::schema::DataType::STRING);
}

TEST(AstToQueryMap, isoWeekAcceptsDateLiteral) {
   auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW(
      (void)parseAndConvertToQueryTree("data.map({w := '2026-03-17'::date.isoWeek()})", tables)
   );
}

TEST(AstToQueryMap, isoWeekOnUnknownColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({w := nope.isoWeek()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("isoWeek() input references unknown column 'nope'")
      )
   );
}

TEST(AstToQueryMap, isoWeekOnNonDateColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({w := id.isoWeek()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("isoWeek(): the input id must be a date, but is of type STRING")
      )
   );
}

TEST(AstToQueryMap, hashResolvesToInt64) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.map({h := hash(5)})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   const auto found =
      std::ranges::find_if(output_schema, [](const auto& col) { return col.name == "h"; });
   ASSERT_NE(found, output_schema.end());
   EXPECT_EQ(found->type, rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, hashAcceptsInt32Input) {
   auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({h := 5::int32.hash()})", tables));
}

TEST(AstToQueryMap, hashOnUnknownColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({h := nope.hash()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("hash() input references unknown column 'nope'")
      )
   );
}

TEST(AstToQueryMap, hashOnStringColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({h := id.hash()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("hash(): the input id must be an integer, but is of type STRING")
      )
   );
}

TEST(AstToQueryMap, hashOnDateColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({h := date.hash()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("hash(): the input date must be an integer, but is of type DATE32")
      )
   );
}

TEST(AstToQueryMap, hashWithoutArgumentThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({h := hash()})", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("hash() requires argument 'input'"))
   );
}

rhydb::schema::DataTypePtr bitwiseXorType(const std::string& arguments) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree =
      parseAndConvertToQueryTree("data.map({r := bitwiseXor(" + arguments + ")})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   const auto found =
      std::ranges::find_if(output_schema, [](const auto& col) { return col.name == "r"; });
   EXPECT_NE(found, output_schema.end());
   return found != output_schema.end() ? found->type : nullptr;
}

void expectBitwiseXorThrows(const std::string& query, const std::string& message) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree(query, tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(message))
   );
}

TEST(AstToQueryMap, bitwiseXorOfTwoInt32IsInt32) {
   EXPECT_EQ(bitwiseXorType("id::int32, id::int32"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, bitwiseXorOfTwoInt64IsInt64) {
   EXPECT_EQ(bitwiseXorType("id::int64, id::int64"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, bitwiseXorOfInt32AndInt64IsInt64) {
   EXPECT_EQ(bitwiseXorType("id::int32, id::int64"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(bitwiseXorType("id::int64, id::int32"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, bitwiseXorOfInt32AndIntegerLiteralIsInt64) {
   EXPECT_EQ(bitwiseXorType("id::int32, 1"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(bitwiseXorType("1, id::int32"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, bitwiseXorOfInt32AndInt32LiteralIsInt32) {
   EXPECT_EQ(bitwiseXorType("id::int32, 1::int32"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, bitwiseXorOfIntegerLiteralsIsInt64) {
   EXPECT_EQ(bitwiseXorType("123, 456"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, bitwiseXorAcceptsMethodSyntax) {
   const auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW(
      (void)parseAndConvertToQueryTree("data.map({r := id::int32.bitwiseXor(1)})", tables)
   );
}

TEST(AstToQueryMap, bitwiseXorOnStringLeftThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(id, 1)})",
      "bitwiseXor(): the left argument id must be an integer, but is of type STRING"
   );
}

TEST(AstToQueryMap, bitwiseXorOnStringRightThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, id)})",
      "bitwiseXor(): the right argument id must be an integer, but is of type STRING"
   );
}

TEST(AstToQueryMap, bitwiseXorOnDateThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(date, 1)})",
      "bitwiseXor(): the left argument date must be an integer, but is of type DATE32"
   );
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, date)})",
      "bitwiseXor(): the right argument date must be an integer, but is of type DATE32"
   );
}

TEST(AstToQueryMap, bitwiseXorOnFloatThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1.5, 1)})",
      "bitwiseXor(): the left argument 1.5 must be an integer, but is of type FLOAT"
   );
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, 1.5)})",
      "bitwiseXor(): the right argument 1.5 must be an integer, but is of type FLOAT"
   );
}

TEST(AstToQueryMap, bitwiseXorOnBooleanThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(true, 1)})",
      "bitwiseXor(): the left argument true must be an integer, but is of type BOOL"
   );
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, true)})",
      "bitwiseXor(): the right argument true must be an integer, but is of type BOOL"
   );
}

TEST(AstToQueryMap, bitwiseXorOnUnknownColumnThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(nope, 1)})",
      "bitwiseXor() left argument references unknown column 'nope'"
   );
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, nope)})",
      "bitwiseXor() right argument references unknown column 'nope'"
   );
}

TEST(AstToQueryMap, bitwiseXorWithoutRightArgumentThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1)})", "bitwiseXor() requires argument 'right'"
   );
}

TEST(AstToQueryMap, bitwiseXorWithoutArgumentsThrows) {
   expectBitwiseXorThrows("data.map({r := bitwiseXor()})", "bitwiseXor() requires argument 'left'");
}

TEST(AstToQueryMap, bitwiseXorWithThreeArgumentsThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, 2, 3)})", "bitwiseXor() received too many positional arguments"
   );
}

TEST(AstToQueryMap, bitwiseXorOfBareNullThrows) {
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(null, 1)})", "bitwiseXor() left argument must be a literal value"
   );
   expectBitwiseXorThrows(
      "data.map({r := bitwiseXor(1, null)})", "bitwiseXor() right argument must be a literal value"
   );
}

rhydb::schema::DataTypePtr sumType(const std::string& expression) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree =
      parseAndConvertToQueryTree("data.map({r := " + expression + "})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   const auto found =
      std::ranges::find_if(output_schema, [](const auto& col) { return col.name == "r"; });
   EXPECT_NE(found, output_schema.end());
   return found != output_schema.end() ? found->type : nullptr;
}

void expectSumThrows(const std::string& expression, const std::string& message) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.map({r := " + expression + "})", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(message))
   );
}

TEST(AstToQueryMap, sumOfTwoInt32IsInt32) {
   EXPECT_EQ(sumType("id::int32 + id::int32"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, sumOfTwoInt64IsInt64) {
   EXPECT_EQ(sumType("id::int64 + id::int64"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, sumOfTwoFloatsIsFloat) {
   EXPECT_EQ(sumType("id::float + id::float"), rhydb::schema::DataType::FLOAT);
}

TEST(AstToQueryMap, integerLiteralTakesTheTypeOfTheOtherOperand) {
   EXPECT_EQ(sumType("id::int32 + 1"), rhydb::schema::DataType::INT32);
   EXPECT_EQ(sumType("1 + id::int32"), rhydb::schema::DataType::INT32);
   EXPECT_EQ(sumType("id::int64 + 1"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(sumType("1 + id::int64"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(sumType("id::float + 1"), rhydb::schema::DataType::FLOAT);
   EXPECT_EQ(sumType("1 + id::float"), rhydb::schema::DataType::FLOAT);
}

TEST(AstToQueryMap, sumOfLiteralsHasTheTypeOfTheLiterals) {
   EXPECT_EQ(sumType("1 + 2"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(sumType("1.5 + 2.5"), rhydb::schema::DataType::FLOAT);
   EXPECT_EQ(sumType("1 + 2.5"), rhydb::schema::DataType::FLOAT);
   EXPECT_EQ(sumType("1::int32 + 2"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, sumOfTypedNullKeepsTheType) {
   EXPECT_EQ(sumType("null::int32 + id::int32"), rhydb::schema::DataType::INT32);
   EXPECT_EQ(sumType("id::float + null::float"), rhydb::schema::DataType::FLOAT);
}

TEST(AstToQueryMap, sumAcceptsAllSyntaxes) {
   EXPECT_EQ(sumType("id::int32 + id::int32"), sumType("\"+\"(id::int32, id::int32)"));
   EXPECT_EQ(sumType("id::int32 + id::int32"), sumType("id::int32.\"+\"(id::int32)"));
}

TEST(AstToQueryMap, sumChainKeepsTheType) {
   EXPECT_EQ(sumType("id::int32 + 1 + id::int32 + 2"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, sumOfDifferentTypesThrows) {
   expectSumThrows(
      "id::int32 + id::int64",
      "'+': the operands must have the same type, but id::int32 is of type INT32 and id::int64 is "
      "of type INT64; cast one of them, e.g. (id::int32)::int64"
   );
   expectSumThrows(
      "id::int64 + id::int32",
      "'+': the operands must have the same type, but id::int64 is of type INT64 and id::int32 is "
      "of type INT32; cast one of them, e.g. (id::int32)::int64"
   );
   expectSumThrows(
      "id::int32 + id::float",
      "'+': the operands must have the same type, but id::int32 is of type INT32 and id::float is "
      "of type FLOAT; cast one of them, e.g. (id::int32)::float"
   );
   expectSumThrows(
      "id::float + id::int64",
      "'+': the operands must have the same type, but id::float is of type FLOAT and id::int64 is "
      "of type INT64; cast one of them, e.g. (id::int64)::float"
   );
}

TEST(AstToQueryMap, sumOfDifferentTypedLiteralsThrows) {
   expectSumThrows(
      "1::int32 + 1.5",
      "'+': the operands must have the same type, but 1::int32 is of type INT32 and 1.5 is of "
      "type FLOAT"
   );
}

TEST(AstToQueryMap, castIntegerLiteralKeepsItsTypeInASum) {
   expectSumThrows(
      "1::int64 + 2::int32",
      "'+': the operands must have the same type, but 1::int64 is of type INT64 and 2::int32 is of "
      "type INT32; cast one of them, e.g. (2::int32)::int64"
   );
   expectSumThrows(
      "2::int32 + 1::int64",
      "'+': the operands must have the same type, but 2::int32 is of type INT32 and 1::int64 is of "
      "type INT64; cast one of them, e.g. (2::int32)::int64"
   );
   expectSumThrows(
      "id::int32 + 1::int64",
      "'+': the operands must have the same type, but id::int32 is of type INT32 and 1::int64 is "
      "of type INT64"
   );
   expectSumThrows(
      "-1::int64 + id::float",
      "'+': the operands must have the same type, but -1::int64 is of type INT64 and id::float is "
      "of type FLOAT"
   );
   EXPECT_EQ(sumType("1::int64 + 2"), rhydb::schema::DataType::INT64);
   EXPECT_EQ(sumType("-1 + id::int32"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, sumOfStringsThrowsWithAHintAtConcat) {
   expectSumThrows(
      "id + 'x'",
      "'+': the left operand id must be an int32, int64 or float, but is of type STRING; use "
      "concat() to concatenate strings"
   );
   expectSumThrows(
      "1 + id",
      "'+': the right operand id must be an int32, int64 or float, but is of type STRING; use "
      "concat() to concatenate strings"
   );
}

TEST(AstToQueryMap, sumOfDateThrows) {
   expectSumThrows(
      "date + 1",
      "'+': the left operand date must be an int32, int64 or float, but is of type DATE32"
   );
}

TEST(AstToQueryMap, sumOfBooleanThrows) {
   expectSumThrows(
      "true + 1", "'+': the left operand true must be an int32, int64 or float, but is of type BOOL"
   );
   expectSumThrows(
      "1 + id::boolean",
      "'+': the right operand id::boolean must be an int32, int64 or float, but is of type BOOL"
   );
}

TEST(AstToQueryMap, sumOfLiteralThatDoesNotFitThrows) {
   expectSumThrows("id::int32 + 3000000000", "'+': cannot cast 3000000000 from INT64 to INT32");
   expectSumThrows("3000000000 + id::int32", "'+': cannot cast 3000000000 from INT64 to INT32");
}

TEST(AstToQueryMap, sumOfBareNullThrows) {
   expectSumThrows("id::int32 + null", "'+' right operand must be a literal value");
   expectSumThrows("null + id::int32", "'+' left operand must be a literal value");
}

TEST(AstToQueryMap, sumOfUnknownColumnThrows) {
   expectSumThrows("nope + 1", "'+' left operand references unknown column 'nope'");
   expectSumThrows("1 + nope", "'+' right operand references unknown column 'nope'");
}

TEST(AstToQueryMap, sumWithoutRightArgumentThrows) {
   expectSumThrows("\"+\"(1)", "+() requires argument 'right'");
}

TEST(AstToQueryMap, sumWithThreeArgumentsThrows) {
   expectSumThrows("\"+\"(1, 2, 3)", "+() received too many positional arguments");
}

TEST(AstToQueryFilter, sumRejectedAsFilterPredicate) {
   EXPECT_THAT(
      []() { (void)parseFilter("a + 1", {{.name = "a", .type = rhydb::schema::DataType::INT32}}); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "scalar function '+' produces a INT32 value and cannot be used as a filter predicate"
      ))
   );
}

TEST(AstToQueryFilter, bitwiseXorRejectedAsFilterPredicate) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "bitwiseXor(a, 1)", {{.name = "a", .type = rhydb::schema::DataType::INT32}}
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "scalar function 'bitwiseXor' produces a INT64 value and cannot be used as a filter "
         "predicate"
      ))
   );
}

TEST(AstToQueryMap, concatResolvesToStringOfTwoColumns) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.map({c := concat(id, id)})", tables);
   const auto output_schema = query_tree->getOutputSchema();
   const auto found =
      std::ranges::find_if(output_schema, [](const auto& col) { return col.name == "c"; });
   ASSERT_NE(found, output_schema.end());
   EXPECT_EQ(found->type, rhydb::schema::DataType::STRING);
}

TEST(AstToQueryMap, concatAcceptsMethodSyntaxAndLiterals) {
   const auto tables = makeTablesWithDefault();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({c := id.concat('!')})", tables));
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree("data.map({c := concat('a', 'b')})", tables));
}

TEST(AstToQueryMap, concatAcceptsDictionaryEncodedColumn) {
   const auto tables = makeTablesWithDictionaryEncodedColumn();
   EXPECT_NO_THROW(
      (void)parseAndConvertToQueryTree("data.map({c := concat(lineage, '!')})", tables)
   );
}

TEST(AstToQueryMap, concatOnNonStringLeftThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := concat(date, id)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "concat(): the left argument date must be a string, but is of type DATE32"
      ))
   );
}

TEST(AstToQueryMap, concatOnNonStringRightThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := concat(id, date)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "concat(): the right argument date must be a string, but is of type DATE32"
      ))
   );
}

TEST(AstToQueryMap, concatOnUnknownColumnThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := concat(nope, id)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("concat() left argument references unknown column 'nope'")
      )
   );
}

rhydb::schema::DataTypePtr outputTypeOf(
   const rhydb::query_engine::operators::QueryNodePtr& query_tree,
   const std::string& column_name
) {
   const auto output_schema = query_tree->getOutputSchema();
   const auto found = std::ranges::find_if(output_schema, [&](const auto& column) {
      return column.name == column_name;
   });
   EXPECT_NE(found, output_schema.end());
   return found != output_schema.end() ? found->type : nullptr;
}

TEST(AstToQueryMap, coalesceResolvesToTypeOfItsArguments) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree(
      "data.map({s := coalesce(id, 'none'), d := date.coalesce('2020-01-01'::date)})", tables
   );
   EXPECT_EQ(outputTypeOf(query_tree, "s"), rhydb::schema::DataType::STRING);
   EXPECT_EQ(outputTypeOf(query_tree, "d"), rhydb::schema::DataType::DATE32);
}

TEST(AstToQueryMap, coalesceOfDictionaryEncodedColumnResolvesToPlainType) {
   const auto tables = makeTablesWithDictionaryEncodedColumn();
   const auto query_tree =
      parseAndConvertToQueryTree("data.map({c := coalesce(lineage, id)})", tables);
   EXPECT_EQ(outputTypeOf(query_tree, "c"), rhydb::schema::DataType::STRING);
}

TEST(AstToQueryMap, coalesceAdaptsIntegerLiteralToInt32) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree(
      "data.map({a := coalesce(3::int32, 0), b := coalesce(0, 3::int32)})", tables
   );
   EXPECT_EQ(outputTypeOf(query_tree, "a"), rhydb::schema::DataType::INT32);
   EXPECT_EQ(outputTypeOf(query_tree, "b"), rhydb::schema::DataType::INT32);
}

TEST(AstToQueryMap, coalesceAdaptsIntegerLiteralToFloat) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree(
      "data.map({a := coalesce(1.5, 2), b := coalesce(2, 1.5)})", tables
   );
   EXPECT_EQ(outputTypeOf(query_tree, "a"), rhydb::schema::DataType::FLOAT);
   EXPECT_EQ(outputTypeOf(query_tree, "b"), rhydb::schema::DataType::FLOAT);
}

TEST(AstToQueryMap, coalesceOfIntegerLiteralsIsInt64) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.map({a := coalesce(1, 2)})", tables);
   EXPECT_EQ(outputTypeOf(query_tree, "a"), rhydb::schema::DataType::INT64);
}

TEST(AstToQueryMap, coalesceTakesTypeOfBareNull) {
   const auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree(
      "data.map({a := coalesce(null, id), b := coalesce(date, null)})", tables
   );
   EXPECT_EQ(outputTypeOf(query_tree, "a"), rhydb::schema::DataType::STRING);
   EXPECT_EQ(outputTypeOf(query_tree, "b"), rhydb::schema::DataType::DATE32);
}

TEST(AstToQueryMap, coalesceOfTwoBareNullsThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := coalesce(null, null)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "coalesce(): at least one argument must have a type, e.g. null::int32"
      ))
   );
}

TEST(AstToQueryMap, coalesceOfDifferentTypesThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := coalesce(id, date)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "coalesce(): the arguments must have the same type, but id is of type STRING and date is "
         "of type DATE32"
      ))
   );
}

TEST(AstToQueryMap, coalesceDoesNotAdaptFloatLiteralToInt32) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := coalesce(3::int32, 1.5)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("coalesce(): the arguments must have the same type")
      )
   );
}

TEST(AstToQueryMap, coalesceDoesNotAdaptIntegerLiteralToString) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.map({c := coalesce(id, 0)})", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "coalesce(): the arguments must have the same type, but id is of type STRING and 0 is of "
         "type INT64"
      ))
   );
}

TEST(AstToQueryMap, coalesceWithOutOfRangeIntegerLiteralThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "data.map({c := coalesce(3::int32, 3000000000)})", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "coalesce(): cannot cast 3000000000 from INT64 to INT32: Integer value 3000000000 not in "
         "range"
      ))
   );
}

TEST(AstToQueryMap, coalesceOnUnknownColumnThrows) {
   const auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({c := coalesce(nope, id)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("coalesce() left argument references unknown column 'nope'")
      )
   );
}

TEST(AstToQueryFilter, coalesceOfStringsRejectedAsFilterPredicate) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "coalesce(id, id)", {{.name = "id", .type = rhydb::schema::DataType::STRING}}
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "scalar function 'coalesce' produces a STRING value and cannot be used as a filter "
         "predicate"
      ))
   );
}

TEST(AstToQueryFilter, concatRejectedAsFilterPredicate) {
   EXPECT_THAT(
      []() {
         (void)parseFilter(
            "concat(id, id)", {{.name = "id", .type = rhydb::schema::DataType::STRING}}
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "scalar function 'concat' produces a STRING value and cannot be used as a filter predicate"
      ))
   );
}

TEST(AstToQueryFilter, acceptsNamedCondition) {
   auto tables = makeTablesWithDefault();
   const auto query_tree =
      parseAndConvertToQueryTree("data.filter(condition:=id = 'some_id')", tables);
   EXPECT_EQ(query_tree->getOutputSchema().size(), 2);
}

TEST(AstToQueryFilter, oldPredicateParameterNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.filter(predicate:=id = 'some_id')", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("filter() received unknown argument 'predicate'")
      )
   );
}

TEST(AstToQueryFilter, nonBooleanScalarFunctionRejected) {
   EXPECT_THAT(
      []() {
         (void)parseFilter("id.at(2)", {{.name = "id", .type = rhydb::schema::DataType::STRING}});
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "scalar function 'at' produces a STRING value and cannot be used as a filter predicate"
      ))
   );
}

// --- order ---

TEST(AstToQueryOrderBy, acceptsNamedBy) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.order(by:={date.desc()})", tables);
   EXPECT_EQ(query_tree->getOutputSchema().size(), 2);
}

TEST(AstToQueryOrderBy, acceptsPositionalBy) {
   auto tables = makeTablesWithDefault();
   const auto query_tree = parseAndConvertToQueryTree("data.order({date.desc()})", tables);
   EXPECT_EQ(query_tree->getOutputSchema().size(), 2);
}

TEST(AstToQueryOrderBy, oldFieldsParameterNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.order(fields:={date})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("order() received unknown argument 'fields'")
      )
   );
}

TEST(AstToQueryOrderBy, fieldUnsupportedTypeThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.order(by:={'value'})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("order field must be an identifier or asc()/desc() call")
      )
   );
}

TEST(AstToQueryOrderBy, unsupportedFunctionNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.order(by:={foo(bar)})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("order field must be an identifier or asc()/desc() call, got 'foo'")
      )
   );
}

TEST(AstToQueryOrderBy, ascWrongArgCountThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&]() { (void)parseAndConvertToQueryTree("data.order(by:={asc()})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("asc() expects exactly one argument")
      )
   );
}

TEST(AstToQueryOrderBy, unknownFieldThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.order(by:={nonexistent})", tables); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("OrderByField nonexistent is not contained in the result")
      )
   );
}

TEST(AstToQueryOrderBy, unknownFieldInAscThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.order(by:={asc(nonexistent)})", tables);
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("OrderByField nonexistent is not contained in the result")
      )
   );
}

// --- limit ---

TEST(AstToQueryLimit, zeroLimitThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.limit(0)", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("limit must be a positive number"))
   );
}

// --- withOrdinality ---

TEST(AstToQueryWithOrdinality, collisionWithExistingColumnThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.withOrdinality(as:=id)", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "withOrdinality() cannot add the column 'id', the input already has a column with that "
         "name"
      ))
   );
}

TEST(AstToQueryWithOrdinality, nonIdentifierNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() { (void)parseAndConvertToQueryTree("data.withOrdinality(as:='x')", tables); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("expected identifier"))
   );
}

TEST(AstToQueryWithOrdinality, collisionWithDefaultNameThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree("data.map({ordinality := id}).withOrdinality()", tables);
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "withOrdinality() cannot add the column 'ordinality', the input already has a column with "
         "that name"
      ))
   );
}

// --- buildScanNode ---

TEST(AstToQueryBuildScanNode, tableNotFoundThrows) {
   EXPECT_THAT(
      []() { (void)parseAndConvertToQueryTree("unknown", {}); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("table 'unknown' not found in database")
      )
   );
}

// --- nOf ---

TEST(AstToQueryNOf, countNotIntegerThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("nOf('two', {country = 'Switzerland'})"); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("expected integer literal"))
   );
}

TEST(AstToQueryNOf, childrenNotSetLiteralThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("nOf(1, country = 'Switzerland')"); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("expected set literal"))
   );
}

TEST(AstToQueryNOf, matchExactlyNotBoolThrows) {
   EXPECT_THAT(
      []() { (void)parseFilter("nOf(1, {country = 'Switzerland'}, matchExactly:='yes')"); },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr("expected boolean literal"))
   );
}

// --- collectJoinKeys ---

TEST(AstToQueryJoin, onExpressionNotABinaryExpressionThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "join(data.project({id}), data.map({pk := id}).project({pk}), id)", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "join() on-expression must be an equality between a left and a right column, or a "
         "conjunction (&&) of such equalities"
      ))
   );
}

TEST(AstToQueryJoin, conjunctOfOnExpressionNotABinaryExpressionThrows) {
   // The same check, but reached through the recursive descent into a '&&' conjunction.
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "join(data.project({id, date}), data.map({pk := id}).project({pk}), id = pk && "
            "date)",
            tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "join() on-expression must be an equality between a left and a right column, or a "
         "conjunction (&&) of such equalities"
      ))
   );
}

TEST(AstToQueryJoin, onExpressionNotAnEqualityThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "join(data.project({id}), data.map({pk := id}).project({pk}), id <> pk)", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "join() on-expression only supports equality (=) comparisons, optionally combined with "
         "'&&'"
      ))
   );
}

TEST(AstToQueryJoin, onExpressionEqualityOfTwoColumnsOfTheSameInputThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "join(data.project({id, date}), data.map({pk := id}).project({pk}), id = date)", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "join() on-expression equality must reference one column from each input, but both 'id' "
         "and 'date' resolve to the same input"
      ))
   );
}

TEST(AstToQueryJoin, onExpressionEqualityOfMismatchingColumnTypesThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         auto query_tree = parseAndConvertToQueryTree(
            "join(data.project({id}), data.map({num := 3}).project({num}), id = num)", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(::testing::HasSubstr(
         "join() on-expression equality must reference equal column types from each input, but "
         "'id' and 'num' have mismatching types STRING and INT64"
      ))
   );
}

// A dictionary-encoded column and a plain string column both materialize as an arrow utf8 array,
// so they are interchangeable as join keys - e.g. joining a transitiveClosure() result (always
// plain STRING) against an indexed lineage column, which is necessarily dictionary-encoded.
TEST(AstToQueryJoin, onExpressionEqualityOfStringAndDictionaryEncodedColumnsSucceeds) {
   auto tables = makeTablesWithDictionaryEncodedColumn();
   EXPECT_NO_THROW((void)parseAndConvertToQueryTree(
      "join(data.project({id}), data.map({lin := lineage}).project({lin}), id = lin)", tables
   ));
}

// --- resolveJoinColumn ---

TEST(AstToQueryJoin, onExpressionComparingANonIdentifierThrows) {
   auto tables = makeTablesWithDefault();
   EXPECT_THAT(
      [&tables]() {
         (void)parseAndConvertToQueryTree(
            "join(data.project({id}), data.map({pk := id}).project({pk}), id = 'value')", tables
         );
      },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("join() on-expression must compare column identifiers")
      )
   );
}

// --- convertExpression ---

TEST(AstToQueryConvertExpression, nonIdentifierNonFunctionCallThrows) {
   EXPECT_THAT(
      []() { (void)parseAndConvertToQueryTree("42", {}); },
      ThrowsMessage<IllegalQueryException>(
         ::testing::HasSubstr("expected table reference or function call")
      )
   );
}

}  // namespace
