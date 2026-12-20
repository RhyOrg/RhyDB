#include "rhydb/query_engine/scalar_expressions/nof.h"

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <vector>

#include <gtest/gtest.h>
#include <nlohmann/json.hpp>
#include <roaring/roaring.hh>

#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/storage/column/bool_column.h"
#include "rhydb/storage/column/row_layout.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/table.h"
#include "rhydb/test/query_fixture.test.h"

namespace rhydb::query_engine::scalar_expressions {

// --- toString tests ---

TEST(NOfToString, shouldFormatAtLeastN) {
   ScalarExpressionVector children;
   children.emplace_back(std::make_unique<BoolLiteral>(true));
   children.emplace_back(std::make_unique<BoolLiteral>(true));
   children.emplace_back(std::make_unique<BoolLiteral>(true));

   const NOf nof(std::move(children), 2, false);

   EXPECT_EQ(nof.toString(), "[2-of:true, true, true]");
}

TEST(NOfToString, shouldFormatExactlyN) {
   ScalarExpressionVector children;
   children.emplace_back(std::make_unique<BoolLiteral>(true));
   children.emplace_back(std::make_unique<BoolLiteral>(true));

   const NOf nof(std::move(children), 1, true);

   EXPECT_EQ(nof.toString(), "[exactly-1-of:true, true]");
}

TEST(NOfToString, shouldHandleSingleChild) {
   ScalarExpressionVector children;
   children.emplace_back(std::make_unique<BoolLiteral>(true));

   const NOf nof(std::move(children), 1, false);

   EXPECT_EQ(nof.toString(), "[1-of:true]");
}

TEST(NOfToString, shouldHandleEmptyChildren) {
   ScalarExpressionVector children;

   const NOf nof(std::move(children), 0, false);

   EXPECT_EQ(nof.toString(), "[0-of:]");
}

// --- compile with null rows ---

namespace {

using schema::ColumnIdentifier;
using schema::DataType;
using storage::column::BoolColumn;
using storage::column::ColumnMetadata;
using storage::column::RowLayout;
using storage::column::StringColumnMetadata;

/// A table whose bool columns `a` and `b` hold every combination of true, false and null:
/// a = [T, T, T, F, F, F, N, N, N], b = [T, F, N, T, F, N, T, F, N]
storage::Table tableOfAllBoolCombinations() {
   const ColumnIdentifier primary_key{.name = "key", .type = DataType::STRING};
   const ColumnIdentifier column_a{.name = "a", .type = DataType::BOOL};
   const ColumnIdentifier column_b{.name = "b", .type = DataType::BOOL};
   const std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> column_metadata{
      {primary_key, std::make_shared<StringColumnMetadata>(primary_key.name)},
      {column_a, std::make_shared<ColumnMetadata>(column_a.name)},
      {column_b, std::make_shared<ColumnMetadata>(column_b.name)},
   };
   storage::Table table(
      schema::TableName::getDefault(),
      std::make_shared<schema::TableSchema>(column_metadata, primary_key)
   );
   constexpr std::optional<bool> NUL = std::nullopt;
   RHYDB_ASSERT(table.getColumn<BoolColumn>("a")
                   .appendChunk({true, true, true, false, false, false, NUL, NUL, NUL})
                   .has_value());
   RHYDB_ASSERT(table.getColumn<BoolColumn>("b")
                   .appendChunk({true, false, NUL, true, false, NUL, true, false, NUL})
                   .has_value());
   table.row_layout = RowLayout::of(9);
   table.row_count = 9;
   return table;
}

roaring::Roaring selectedRows(
   const storage::Table& table,
   int number_of_matchers,
   bool match_exactly,
   bool with_null_rows
) {
   ScalarExpressionVector children;
   children.emplace_back(
      std::make_unique<FieldRef>(ColumnIdentifier{.name = "a", .type = DataType::BOOL})
   );
   children.emplace_back(
      std::make_unique<FieldRef>(ColumnIdentifier{.name = "b", .type = DataType::BOOL})
   );
   const NOf nof(std::move(children), number_of_matchers, match_exactly);
   return nof.compile(table, with_null_rows)->evaluate().toRoaring();
}

}  // namespace

TEST(NOfCompile, exactlyNWithoutNullRowsSelectsTheTrueRows) {
   const auto table = tableOfAllBoolCombinations();
   // Exactly-n is true where exactly n children are true and none is null
   EXPECT_EQ(selectedRows(table, 0, true, false), roaring::Roaring({4}));
   EXPECT_EQ(selectedRows(table, 1, true, false), roaring::Roaring({1, 3}));
   EXPECT_EQ(selectedRows(table, 2, true, false), roaring::Roaring({0}));
}

TEST(NOfCompile, exactlyNWithNullRowsSelectsTheTrueOrNullRows) {
   const auto table = tableOfAllBoolCombinations();
   // Exactly-n is true or null where at most n children are true and at least n are true or null
   EXPECT_EQ(selectedRows(table, 0, true, true), roaring::Roaring({4, 5, 7, 8}));
   EXPECT_EQ(selectedRows(table, 1, true, true), roaring::Roaring({1, 2, 3, 5, 6, 7, 8}));
   EXPECT_EQ(selectedRows(table, 2, true, true), roaring::Roaring({0, 2, 6, 8}));
}

TEST(NOfCompile, nestedExactlyNPropagatesNull) {
   const auto table = tableOfAllBoolCombinations();
   // `exactly 0 of {a}` is true where a is false and null where a is null, so
   // `exactly 0 of {exactly 0 of {a}}` is true where a is true and null where a is null
   const auto nested = [&](bool with_null_rows) {
      ScalarExpressionVector inner_children;
      inner_children.emplace_back(
         std::make_unique<FieldRef>(ColumnIdentifier{.name = "a", .type = DataType::BOOL})
      );
      ScalarExpressionVector outer_children;
      outer_children.emplace_back(std::make_unique<NOf>(std::move(inner_children), 0, true));
      const NOf outer(std::move(outer_children), 0, true);
      return outer.compile(table, with_null_rows)->evaluate().toRoaring();
   };
   EXPECT_EQ(nested(false), roaring::Roaring({0, 1, 2}));
   EXPECT_EQ(nested(true), roaring::Roaring({0, 1, 2, 6, 7, 8}));
}

TEST(NOfCompile, atLeastNWithNullRowsSelectsTheTrueOrNullRows) {
   const auto table = tableOfAllBoolCombinations();
   EXPECT_EQ(selectedRows(table, 1, false, false), roaring::Roaring({0, 1, 2, 3, 6}));
   EXPECT_EQ(selectedRows(table, 1, false, true), roaring::Roaring({0, 1, 2, 3, 5, 6, 7, 8}));
   EXPECT_EQ(selectedRows(table, 2, false, true), roaring::Roaring({0, 2, 6, 8}));
}

// --- nested exactly-n-of must not grow exponentially (#1903) ---

namespace {

/// `[exactly-1-of: [exactly-1-of: ... [exactly-1-of: a, b] ..., b], b]`, nested `depth` levels deep
std::unique_ptr<ScalarExpression> nestedExactlyOneOf(int depth) {
   std::unique_ptr<ScalarExpression> expression =
      std::make_unique<FieldRef>(ColumnIdentifier{.name = "a", .type = DataType::BOOL});
   for (int level = 0; level < depth; ++level) {
      ScalarExpressionVector children;
      children.push_back(std::move(expression));
      children.emplace_back(
         std::make_unique<FieldRef>(ColumnIdentifier{.name = "b", .type = DataType::BOOL})
      );
      expression = std::make_unique<NOf>(std::move(children), 1, true);
   }
   return expression;
}

}  // namespace

TEST(NOfCompile, moderatelyNestedExactlyNCompiles) {
   const auto table = tableOfAllBoolCombinations();
   // `[exactly-1-of: a, b]` is `a xor b`, so nesting it an even number of times yields `a`, which
   // is null where a or b is null
   EXPECT_EQ(
      nestedExactlyOneOf(10)->compile(table, false)->evaluate().toRoaring(),
      roaring::Roaring({0, 1})
   );
   EXPECT_EQ(
      nestedExactlyOneOf(10)->compile(table, true)->evaluate().toRoaring(),
      roaring::Roaring({0, 1, 2, 5, 6, 7, 8})
   );
}

TEST(NOfCompile, deeplyNestedExactlyNIsRejected) {
   const auto table = tableOfAllBoolCombinations();
   // Without the limit this would compile 2^40 operators
   EXPECT_THROW(std::ignore = nestedExactlyOneOf(40)->compile(table, false), IllegalQueryException);
}

TEST(NOfRewrite, deeplyNestedExactlyNIsRejected) {
   const auto table = tableOfAllBoolCombinations();
   EXPECT_THROW(
      std::ignore = nestedExactlyOneOf(40)->rewrite(table, ScalarExpression::UPPER_BOUND),
      IllegalQueryException
   );
}

TEST(NOfCompile, deeplyNestedExactlyNThatFoldsToAConstantIsRejected) {
   const auto table = tableOfAllBoolCombinations();
   // `[exactly-0-of: X, true]` is false for every X, so the compiled filter folds to Empty. The
   // query must still be rejected quickly instead of compiling X twice per nesting level.
   std::unique_ptr<ScalarExpression> expression =
      std::make_unique<FieldRef>(ColumnIdentifier{.name = "a", .type = DataType::BOOL});
   for (int level = 0; level < 40; ++level) {
      ScalarExpressionVector children;
      children.push_back(std::move(expression));
      children.push_back(std::make_unique<BoolLiteral>(true));
      expression = std::make_unique<NOf>(std::move(children), 0, true);
   }
   EXPECT_THROW(std::ignore = expression->compile(table, false), IllegalQueryException);
}

TEST(NOfRewrite, wideExactlyNOfLargeChildrenIsRejected) {
   const auto table = tableOfAllBoolCombinations();
   // Every child is below the limit on its own. Their rewritten form has about 7 million nodes in
   // total, so the limit must be checked before all of them are rewritten.
   ScalarExpressionVector children;
   for (int i = 0; i < 1'000; ++i) {
      children.push_back(nestedExactlyOneOf(11));
   }
   const NOf expression(std::move(children), 1, true);
   EXPECT_THROW(
      std::ignore = expression.rewrite(table, ScalarExpression::NONE), IllegalQueryException
   );
}

namespace {

/// `[exactly-1-of: a, a, ..., a]` with 5000 children, wide but below the expansion limit
NOf wideExactlyOneOf() {
   ScalarExpressionVector children;
   for (int i = 0; i < 5'000; ++i) {
      children.emplace_back(
         std::make_unique<FieldRef>(ColumnIdentifier{.name = "a", .type = DataType::BOOL})
      );
   }
   return NOf(std::move(children), 1, true);
}

}  // namespace

TEST(NOfCompile, wideExactlyNBelowTheLimitCompiles) {
   const auto table = tableOfAllBoolCombinations();
   EXPECT_NO_THROW(std::ignore = wideExactlyOneOf().compile(table, false));
}

TEST(NOfRewrite, wideExactlyNBelowTheLimitRewrites) {
   const auto table = tableOfAllBoolCombinations();
   EXPECT_NO_THROW(std::ignore = wideExactlyOneOf().rewrite(table, ScalarExpression::UPPER_BOUND));
}

}  // namespace rhydb::query_engine::scalar_expressions

// --- Query integration tests ---
namespace {

using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json createNOfData(
   const std::string& primary_key,
   const std::string& country,
   const std::string& region,
   const std::string& date
) {
   return nlohmann::json::parse(
      fmt::format(
         R"(
{{
   "primaryKey": "{}",
   "country": "{}",
   "region": "{}",
   "date": "{}",
   "segment1": {{
      "sequence": "ACGT",
      "insertions": []
   }}
}}
)",
         primary_key,
         country,
         region,
         date
      )
   );
}

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
   - name: "primaryKey"
     type: "string"
   - name: "country"
     type: "string"
     generateIndex: true
   - name: "region"
     type: "string"
     generateIndex: true
   - name: "date"
     type: "date"
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "ATGCN"}},
   {},
};

const QueryTestData NOF_TEST_DATA{
   .ndjson_input_data =
      {
         createNOfData("id_0", "Switzerland", "Europe", "2020-01-01"),
         createNOfData("id_1", "Germany", "Europe", "2021-06-15"),
         createNOfData("id_2", "USA", "Americas", "2019-03-20"),
         createNOfData("id_3", "Switzerland", "Europe", "2018-11-01"),
         createNOfData("id_4", "France", "Europe", "2022-07-10"),
      },
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
   .without_unaligned_sequences = true,
};

const QueryTestScenario NOF_AT_LEAST_2_OF_3 = {
   .name = "NOF_AT_LEAST_2_OF_3",
   .query =
      "data.filter(nOf(2, {country = 'Switzerland', country = 'Germany', region = "
      "'Europe'})).project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"Germany","primaryKey":"id_1"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

const QueryTestScenario NOF_AT_LEAST_3_OF_3 = {
   .name = "NOF_AT_LEAST_3_OF_3",
   .query =
      "data"
      ".filter(nOf(3, {country = 'Switzerland', date = '2020-01-01'::date, region = 'Europe'}))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([
{"primaryKey":"id_0"}
])"),
};

const QueryTestScenario NOF_AT_LEAST_3_OF_3_EMPTY = {
   .name = "NOF_AT_LEAST_3_OF_3_EMPTY",
   .query =
      "data.filter(nOf(3, {country = 'Switzerland', country = 'Germany', region = 'Europe'}))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

const QueryTestScenario NOF_AT_LEAST_1_OF_2 = {
   .name = "NOF_AT_LEAST_1_OF_2",
   .query =
      "data.filter(nOf(1, {country = 'Switzerland', country = 'USA'}))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"USA","primaryKey":"id_2"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

const QueryTestScenario NOF_EXACTLY_1_OF_2 = {
   .name = "NOF_EXACTLY_1_OF_2",
   .query =
      "data.filter(nOf(1, {country = 'Switzerland', region = 'Europe'}, matchExactly:=true))"
      ".project({primaryKey, country, region})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Germany","primaryKey":"id_1","region":"Europe"},
{"country":"France","primaryKey":"id_4","region":"Europe"}
])"
   ),
};

const QueryTestScenario NOF_EXACTLY_2_OF_2 = {
   .name = "NOF_EXACTLY_2_OF_2",
   .query =
      "data.filter(nOf(2, {country = 'Switzerland', region = 'Europe'}, matchExactly:=true))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

const QueryTestScenario NOF_AT_LEAST_0 = {
   .name = "NOF_AT_LEAST_0",
   .query =
      "data.filter(nOf(0, {country = 'Switzerland', country = 'Germany'}))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"primaryKey":"id_0"},
{"primaryKey":"id_1"},
{"primaryKey":"id_2"},
{"primaryKey":"id_3"},
{"primaryKey":"id_4"}
])"
   ),
};

const QueryTestScenario NOF_EXACTLY_0 = {
   .name = "NOF_EXACTLY_0",
   .query =
      "data.filter(nOf(0, {country = 'Switzerland', region = 'Europe'}, matchExactly:=true))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"USA","primaryKey":"id_2"}
])"
   ),
};

const QueryTestScenario NOF_WITH_NEGATION = {
   .name = "NOF_WITH_NEGATION",
   .query =
      "data.filter(nOf(2, {country = 'Switzerland', !(country = 'USA')}))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

// --- Gap coverage: handleOrCase with negated child (DeMorgan path) ---
// nOf(1, {country='Switzerland', !(country='Germany')})
// count=1, not exact, 2 children (1 non-negated, 1 negated) → handleOrCase with negated
// child 1: country=Switzerland → id_0, id_3
// child 2: NOT country=Germany → id_0, id_2, id_3, id_4
// at least 1: OR via DeMorgan → id_0, id_2, id_3, id_4
const QueryTestScenario NOF_OR_WITH_NEGATED_CHILD = {
   .name = "NOF_OR_WITH_NEGATED_CHILD",
   .query =
      "data.filter(nOf(1, {country = 'Switzerland', !(country = 'Germany')}))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"USA","primaryKey":"id_2"},
{"country":"Switzerland","primaryKey":"id_3"},
{"country":"France","primaryKey":"id_4"}
])"
   ),
};

// --- Gap coverage: exactly-0-of with 1 non-negated child (Complement) ---
// count=0, exact, 1 non-negated child → Complement(IndexScan)
const QueryTestScenario NOF_EXACTLY_0_SINGLE_NON_NEGATED = {
   .name = "NOF_EXACTLY_0_SINGLE_NON_NEGATED",
   .query =
      "data.filter(nOf(0, {country = 'Switzerland'}, matchExactly:=true))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Germany","primaryKey":"id_1"},
{"country":"USA","primaryKey":"id_2"},
{"country":"France","primaryKey":"id_4"}
])"
   ),
};

// --- Gap coverage: exactly-0-of with 1 negated child (return negated) ---
// count=0, exact, 1 negated child → return the inner (un-negated) operator directly
// NOT country=Switzerland compiles to Complement → mapChildExpressions negates it back →
// negated bucket has the raw IndexScan for country=Switzerland
// exactly-0 with 1 negated child means: the negated child must NOT match
const QueryTestScenario NOF_EXACTLY_0_SINGLE_NEGATED = {
   .name = "NOF_EXACTLY_0_SINGLE_NEGATED",
   .query =
      "data.filter(nOf(0, {!(country = 'Switzerland')}, matchExactly:=true))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

// --- Gap coverage: handleAndCase all negated (Complement(Union)) ---
// Both children are negated → mapChildExpressions puts both in negated bucket
// count=2 == child_count=2 → handleAndCase, non_negated empty → Complement(Union(negated))
// child 1: NOT Switzerland → negated → IndexScan(Switzerland)
// child 2: NOT USA → negated → IndexScan(USA)
// handleAndCase: Complement(Union(Switzerland, USA)) = NOT(Switzerland OR USA)
const QueryTestScenario NOF_ALL_NEGATED_AND_CASE = {
   .name = "NOF_ALL_NEGATED_AND_CASE",
   .query =
      "data.filter(nOf(2, {!(country = 'Switzerland'), !(country = 'USA')}))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Germany","primaryKey":"id_1"},
{"country":"France","primaryKey":"id_4"}
])"
   ),
};

// --- Gap coverage: exactly-0-of with mixed negated/non-negated children (Intersection) ---
// "exactly 0 match" means neither child should be true:
//   country='Switzerland' must not match → not Switzerland
//   !(country='USA') must not match → must be USA
// Result: USA AND NOT Switzerland
const QueryTestScenario NOF_EXACTLY_0_MIXED_NEGATED = {
   .name = "NOF_EXACTLY_0_MIXED_NEGATED",
   .query =
      "data.filter(nOf(0, {country = 'Switzerland', !(country = 'USA')}, matchExactly:=true))"
      ".project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"USA","primaryKey":"id_2"}
])"
   ),
};

const QueryTestScenario NOF_EXACT_COUNT_EXCEEDS_CHILDREN = {
   .name = "NOF_EXACT_COUNT_EXCEEDS_CHILDREN",
   .query =
      "data.filter(nOf(5, {country = 'Switzerland', country = 'USA'}, matchExactly:=true))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

const QueryTestScenario NOF_AT_LEAST_COUNT_EXCEEDS_CHILDREN = {
   .name = "NOF_AT_LEAST_COUNT_EXCEEDS_CHILDREN",
   .query =
      "data.filter(nOf(5, {country = 'Switzerland', country = 'USA'}))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

// --- Gap coverage: single negated child, count=1 (Complement) ---
// count=1, 1 child (negated) → Complement of IndexScan(Switzerland)
const QueryTestScenario NOF_SINGLE_NEGATED_CHILD = {
   .name = "NOF_SINGLE_NEGATED_CHILD",
   .query = "data.filter(nOf(1, {!(country = 'Switzerland')})).project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Germany","primaryKey":"id_1"},
{"country":"USA","primaryKey":"id_2"},
{"country":"France","primaryKey":"id_4"}
])"
   ),
};

// --- Coverage: count=1, 1 non-negated child → return child directly ---
const QueryTestScenario NOF_SINGLE_NON_NEGATED_CHILD = {
   .name = "NOF_SINGLE_NON_NEGATED_CHILD",
   .query = "data.filter(nOf(1, {country = 'Switzerland'})).project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Switzerland","primaryKey":"id_0"},
{"country":"Switzerland","primaryKey":"id_3"}
])"
   ),
};

// --- Gap coverage: exactly-1-of with 3 children → Threshold exact path ---
// count=1, exact, 3 non-trivial children → not handled by trivial/and/or cases → Threshold
// id_0: Switzerland=yes, Germany=no, Europe=yes → 2 matches → no
// id_1: Switzerland=no, Germany=yes, Europe=yes → 2 matches → no
// id_2: Switzerland=no, Germany=no, Europe=no → 0 matches → no
// id_3: Switzerland=yes, Germany=no, Europe=yes → 2 matches → no
// id_4: Switzerland=no, Germany=no, Europe=yes → 1 match → yes
const QueryTestScenario NOF_EXACTLY_1_OF_3_THRESHOLD = {
   .name = "NOF_EXACTLY_1_OF_3_THRESHOLD",
   .query =
      "data.filter(nOf(1, {country = 'Switzerland', country = 'Germany', region = 'Europe'}, "
      "matchExactly:=true)).project({primaryKey, country})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"France","primaryKey":"id_4"}
])"
   ),
};

// --- maybe(nOf(...)) exercises rewriteToNonExact decomposition end-to-end ---
// maybe(nOf(1, {country='Switzerland', region='Europe'}, matchExactly:=true))
// maybe triggers UPPER_BOUND rewrite → NOf exact with k < children.size() decomposes to
// And(nOf(1, ..., false), !nOf(2, ..., false))
// Same semantic result as NOF_EXACTLY_1_OF_2: exactly 1 of {Switzerland, Europe} must match
const QueryTestScenario NOF_MAYBE_EXACT_DECOMPOSITION = {
   .name = "NOF_MAYBE_EXACT_DECOMPOSITION",
   .query =
      "data.filter(maybe(nOf(1, {country = 'Switzerland', region = 'Europe'}, "
      "matchExactly:=true))).project({primaryKey, country, region})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"country":"Germany","primaryKey":"id_1","region":"Europe"},
{"country":"France","primaryKey":"id_4","region":"Europe"}
])"
   ),
};

// --- Coverage: all True children, count goes negative, !exact → Full ---
const QueryTestScenario NOF_ALL_TRUE_CHILDREN = {
   .name = "NOF_ALL_TRUE_CHILDREN",
   .query = "data.filter(nOf(2, {true, true, true})).project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"primaryKey":"id_0"},
{"primaryKey":"id_1"},
{"primaryKey":"id_2"},
{"primaryKey":"id_3"},
{"primaryKey":"id_4"}
])"
   ),
};

// --- Coverage: all True children, count goes negative, exact → Empty ---
const QueryTestScenario NOF_ALL_TRUE_EXACT_EMPTY = {
   .name = "NOF_ALL_TRUE_EXACT_EMPTY",
   .query = "data.filter(nOf(1, {true, true, true}, matchExactly:=true)).project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

// --- Coverage: all False children → all skipped, count > 0 remaining → Empty
const QueryTestScenario NOF_ALL_FALSE_CHILDREN = {
   .name = "NOF_ALL_FALSE_CHILDREN",
   .query = "data.filter(nOf(2, {false, false, false})).project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

// --- Coverage: mix of True/False/real children in mapChildExpressions ---
// True: count 1→0, False: skipped, Switzerland: non-negated bucket
// count=0, !exact → Full → all rows
const QueryTestScenario NOF_MIXED_TRIVIAL_AND_REAL = {
   .name = "NOF_MIXED_TRIVIAL_AND_REAL",
   .query = "data.filter(nOf(1, {true, false, country = 'Switzerland'})).project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"primaryKey":"id_0"},
{"primaryKey":"id_1"},
{"primaryKey":"id_2"},
{"primaryKey":"id_3"},
{"primaryKey":"id_4"}
])"
   ),
};

const QueryTestScenario NOF_NEGATIVE_COUNT = {
   .name = "NOF_NEGATIVE_COUNT",
   .query = "data.filter(nOf(-1, {country = 'Switzerland'})).project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(
      R"([
{"primaryKey":"id_0"},
{"primaryKey":"id_1"},
{"primaryKey":"id_2"},
{"primaryKey":"id_3"},
{"primaryKey":"id_4"}
])"
   ),
};

const QueryTestScenario NOF_NEGATIVE_COUNT_EXACT = {
   .name = "NOF_NEGATIVE_COUNT_EXACT",
   .query =
      "data.filter(nOf(-1, {country = 'Switzerland'}, matchExactly:=true))"
      ".project({primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"([])"),
};

// The tests below put `nOf` into a `map`, which is never pushed into the table scan, so the
// expression is evaluated by Arrow (`toArrowExpression`) and not by the bitmap-based `compile`.
// The children `x > 0` and `y > 0` take every combination of true, false and null over the rows
// id_0..id_8: x = [T, T, T, F, F, F, N, N, N], y = [T, F, N, T, F, N, T, F, N]. `z > 0` is always
// true.
nlohmann::json createArrowData(
   const std::string& primary_key,
   const std::optional<int> x_value,
   const std::optional<int> y_value
) {
   const auto to_json = [](const std::optional<int> value) {
      return value.has_value() ? nlohmann::json(*value) : nlohmann::json(nullptr);
   };
   return {
      {"primaryKey", primary_key},
      {"x", to_json(x_value)},
      {"y", to_json(y_value)},
      {"z", 1},
   };
}

const auto ARROW_DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "x"
      type: "int"
    - name: "y"
      type: "int"
    - name: "z"
      type: "int"
  primaryKey: "primaryKey"
)";

const QueryTestData ARROW_TEST_DATA{
   .ndjson_input_data =
      {
         createArrowData("id_0", 1, 1),
         createArrowData("id_1", 1, -1),
         createArrowData("id_2", 1, std::nullopt),
         createArrowData("id_3", -1, 1),
         createArrowData("id_4", -1, -1),
         createArrowData("id_5", -1, std::nullopt),
         createArrowData("id_6", std::nullopt, 1),
         createArrowData("id_7", std::nullopt, -1),
         createArrowData("id_8", std::nullopt, std::nullopt),
      },
   .database_config = ARROW_DATABASE_CONFIG,
   .reference_genomes = ReferenceGenomes{{}, {}},
};

nlohmann::json createBooleanRows(const std::vector<std::optional<bool>>& values) {
   auto rows = nlohmann::json::array();
   for (size_t i = 0; i < values.size(); ++i) {
      rows.push_back({
         {"primaryKey", "id_" + std::to_string(i)},
         {"r", values[i].has_value() ? nlohmann::json(values[i].value()) : nlohmann::json(nullptr)},
      });
   }
   return rows;
}

constexpr std::optional<bool> NUL = std::nullopt;

QueryTestScenario arrowScenario(
   const std::string& name,
   const std::string& n_of_arguments,
   const std::vector<std::optional<bool>>& expected
) {
   return {
      .name = name,
      .query = "data.map({r := nOf(" + n_of_arguments + ")}).project({primaryKey, r})",
      .expected_query_result = createBooleanRows(expected),
   };
}

const std::string TWO_CHILDREN = "{x > 0, y > 0}";
const std::string EXACTLY = ", matchExactly := true";

const QueryTestScenario ARROW_NOF_AT_LEAST_0_SCENARIO = arrowScenario(
   "ARROW_NOF_AT_LEAST_0_SCENARIO",
   "0, " + TWO_CHILDREN,
   {true, true, true, true, true, true, true, true, true}
);
const QueryTestScenario ARROW_NOF_AT_LEAST_1_SCENARIO = arrowScenario(
   "ARROW_NOF_AT_LEAST_1_SCENARIO",
   "1, " + TWO_CHILDREN,
   {true, true, true, true, false, NUL, true, NUL, NUL}
);
const QueryTestScenario ARROW_NOF_AT_LEAST_2_SCENARIO = arrowScenario(
   "ARROW_NOF_AT_LEAST_2_SCENARIO",
   "2, " + TWO_CHILDREN,
   {true, false, NUL, false, false, false, NUL, false, NUL}
);
const QueryTestScenario ARROW_NOF_AT_LEAST_MORE_THAN_CHILDREN_SCENARIO = arrowScenario(
   "ARROW_NOF_AT_LEAST_MORE_THAN_CHILDREN_SCENARIO",
   "3, " + TWO_CHILDREN,
   {false, false, false, false, false, false, false, false, false}
);
const QueryTestScenario ARROW_NOF_EXACTLY_0_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_0_SCENARIO",
   "0, " + TWO_CHILDREN + EXACTLY,
   {false, false, false, false, true, NUL, false, NUL, NUL}
);
const QueryTestScenario ARROW_NOF_EXACTLY_1_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_1_SCENARIO",
   "1, " + TWO_CHILDREN + EXACTLY,
   {false, true, NUL, true, false, NUL, NUL, NUL, NUL}
);
const QueryTestScenario ARROW_NOF_EXACTLY_2_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_2_SCENARIO",
   "2, " + TWO_CHILDREN + EXACTLY,
   {true, false, NUL, false, false, false, NUL, false, NUL}
);
const QueryTestScenario ARROW_NOF_AT_LEAST_WITH_THREE_CHILDREN_SCENARIO = arrowScenario(
   "ARROW_NOF_AT_LEAST_WITH_THREE_CHILDREN_SCENARIO",
   "2, {x > 0, y > 0, z > 0}",
   {true, true, true, true, false, NUL, true, NUL, NUL}
);
const QueryTestScenario ARROW_NOF_EXACTLY_WITH_THREE_CHILDREN_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_WITH_THREE_CHILDREN_SCENARIO",
   "2, {x > 0, y > 0, z > 0}" + EXACTLY,
   {false, true, NUL, true, false, NUL, NUL, NUL, NUL}
);
// `INT32_MAX + 1` must not overflow when building the exactly-n expression
const QueryTestScenario ARROW_NOF_EXACTLY_INT32_MAX_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_INT32_MAX_SCENARIO",
   "2147483647, " + TWO_CHILDREN + EXACTLY,
   {false, false, false, false, false, false, false, false, false}
);
const QueryTestScenario ARROW_NOF_WITH_SINGLE_CHILD_SCENARIO = arrowScenario(
   "ARROW_NOF_WITH_SINGLE_CHILD_SCENARIO",
   "1, {x > 0}",
   {true, true, true, false, false, false, NUL, NUL, NUL}
);

const QueryTestScenario ARROW_NOF_EXACTLY_WITH_CONSTANT_CHILD_SCENARIO = arrowScenario(
   "ARROW_NOF_EXACTLY_WITH_CONSTANT_CHILD_SCENARIO",
   "1, {x > 0, true}" + EXACTLY,
   {false, false, false, true, true, true, NUL, NUL, NUL}
);

/// `[exactly-1-of: [exactly-1-of: ... x > 0 ..., y > 0], y > 0]`, `depth` levels deep
std::string nestedExactlyOneOfArguments(int depth) {
   std::string arguments = "1, {";
   for (int level = 1; level < depth; ++level) {
      arguments += "nOf(1, {";
   }
   arguments += "x > 0";
   for (int level = 1; level < depth; ++level) {
      arguments += ", y > 0}";
      arguments += EXACTLY;
      arguments += ')';
   }
   arguments += ", y > 0}";
   arguments += EXACTLY;
   return arguments;
}

// Exactly one of two children is their xor, so with an even depth the result is `x > 0` where
// `y > 0` is not null. Expanding each level into two thresholds would not finish.
const QueryTestScenario ARROW_NOF_DEEPLY_NESTED_EXACTLY_SCENARIO = arrowScenario(
   "ARROW_NOF_DEEPLY_NESTED_EXACTLY_SCENARIO",
   nestedExactlyOneOfArguments(40),
   {true, true, NUL, false, false, NUL, NUL, NUL, NUL}
);

}  // namespace

QUERY_TEST(
   NOfArrowTest,
   ARROW_TEST_DATA,
   ::testing::Values(
      ARROW_NOF_AT_LEAST_0_SCENARIO,
      ARROW_NOF_AT_LEAST_1_SCENARIO,
      ARROW_NOF_AT_LEAST_2_SCENARIO,
      ARROW_NOF_AT_LEAST_MORE_THAN_CHILDREN_SCENARIO,
      ARROW_NOF_EXACTLY_0_SCENARIO,
      ARROW_NOF_EXACTLY_1_SCENARIO,
      ARROW_NOF_EXACTLY_2_SCENARIO,
      ARROW_NOF_AT_LEAST_WITH_THREE_CHILDREN_SCENARIO,
      ARROW_NOF_EXACTLY_WITH_THREE_CHILDREN_SCENARIO,
      ARROW_NOF_EXACTLY_INT32_MAX_SCENARIO,
      ARROW_NOF_WITH_SINGLE_CHILD_SCENARIO,
      ARROW_NOF_EXACTLY_WITH_CONSTANT_CHILD_SCENARIO,
      ARROW_NOF_DEEPLY_NESTED_EXACTLY_SCENARIO
   )
);

QUERY_TEST(
   NOf,
   NOF_TEST_DATA,
   ::testing::Values(
      NOF_AT_LEAST_2_OF_3,
      NOF_AT_LEAST_3_OF_3,
      NOF_AT_LEAST_3_OF_3_EMPTY,
      NOF_AT_LEAST_1_OF_2,
      NOF_EXACTLY_1_OF_2,
      NOF_EXACTLY_2_OF_2,
      NOF_AT_LEAST_0,
      NOF_EXACTLY_0,
      NOF_WITH_NEGATION,
      NOF_OR_WITH_NEGATED_CHILD,
      NOF_EXACTLY_0_SINGLE_NON_NEGATED,
      NOF_EXACTLY_0_SINGLE_NEGATED,
      NOF_ALL_NEGATED_AND_CASE,
      NOF_EXACTLY_0_MIXED_NEGATED,
      NOF_EXACT_COUNT_EXCEEDS_CHILDREN,
      NOF_AT_LEAST_COUNT_EXCEEDS_CHILDREN,
      NOF_SINGLE_NEGATED_CHILD,
      NOF_SINGLE_NON_NEGATED_CHILD,
      NOF_EXACTLY_1_OF_3_THRESHOLD,
      NOF_MAYBE_EXACT_DECOMPOSITION,
      NOF_ALL_TRUE_CHILDREN,
      NOF_ALL_TRUE_EXACT_EMPTY,
      NOF_ALL_FALSE_CHILDREN,
      NOF_MIXED_TRIVIAL_AND_REAL,
      NOF_NEGATIVE_COUNT,
      NOF_NEGATIVE_COUNT_EXACT
   )
);
