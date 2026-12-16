#include <memory>
#include <optional>
#include <set>
#include <unordered_set>
#include <vector>

#include <gtest/gtest.h>
#include <re2/re2.h>

#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/query_engine/scalar_expressions/and.h"
#include "rhydb/query_engine/scalar_expressions/comparison.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/has_mutation.h"
#include "rhydb/query_engine/scalar_expressions/int_between.h"
#include "rhydb/query_engine/scalar_expressions/is_null.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/query_engine/scalar_expressions/negation.h"
#include "rhydb/query_engine/scalar_expressions/nof.h"
#include "rhydb/query_engine/scalar_expressions/or.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/query_engine/scalar_expressions/string_in_set.h"
#include "rhydb/query_engine/scalar_expressions/string_search.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::scalar_expressions {

namespace {

using rhydb::schema::ColumnIdentifier;
using rhydb::schema::DataType;
using rhydb::schema::DictionaryType;

const ColumnIdentifier COLUMN_A{
   .name = "country",
   .type = DictionaryType::STRING,
};
const ColumnIdentifier COLUMN_B{.name = "age", .type = DataType::INT32};
const ColumnIdentifier COLUMN_C{.name = "date", .type = DataType::DATE32};
const ColumnIdentifier COLUMN_D{.name = "main", .type = DataType::nucleotideSequence(10)};

std::set<ColumnIdentifier> asSet(const std::vector<ColumnIdentifier>& columns) {
   return {columns.begin(), columns.end()};
}

std::unique_ptr<ScalarExpression> stringInSet(const ColumnIdentifier& column) {
   return std::make_unique<StringInSet>(column, std::unordered_set<std::string>{"x"});
}

std::unique_ptr<ScalarExpression> intBetween(const ColumnIdentifier& column) {
   return std::make_unique<IntBetween>(column, std::optional{1}, std::optional{10});
}

std::unique_ptr<ScalarExpression> isNull(const ColumnIdentifier& column) {
   return std::make_unique<IsNull>(column);
}

}  // namespace

TEST(FreeIUs, fieldRefReferencesItsColumn) {
   const FieldRef field_ref(COLUMN_B);
   EXPECT_EQ(field_ref.freeIUs(), std::vector{COLUMN_B});
}

TEST(FreeIUs, literalReferencesNoColumn) {
   const Int64Literal literal(3);
   EXPECT_TRUE(literal.freeIUs().empty());
}

TEST(FreeIUs, comparisonReferencesTheColumnSideOnly) {
   const Comparison comparison(
      std::make_unique<FieldRef>(COLUMN_B),
      std::make_unique<Int64Literal>(3),
      filter::operators::Comparator::LESS
   );
   EXPECT_EQ(comparison.freeIUs(), std::vector{COLUMN_B});
}

TEST(FreeIUs, leafPredicatesReferenceTheColumnTheyRead) {
   const StringSearch string_search(COLUMN_A, std::make_unique<re2::RE2>("^C"));
   EXPECT_EQ(string_search.freeIUs(), std::vector{COLUMN_A});

   EXPECT_EQ(intBetween(COLUMN_B)->freeIUs(), std::vector{COLUMN_B});
   EXPECT_EQ(isNull(COLUMN_C)->freeIUs(), std::vector{COLUMN_C});

   const HasMutation<Nucleotide> has_mutation(COLUMN_D, /*position_idx=*/5);
   EXPECT_EQ(has_mutation.freeIUs(), std::vector{COLUMN_D});
}

TEST(FreeIUs, negationForwardsChild) {
   const Negation negation(isNull(COLUMN_A));
   EXPECT_EQ(asSet(negation.freeIUs()), std::set{COLUMN_A});
}

TEST(FreeIUs, orUnionsChildren) {
   ScalarExpressionVector children;
   children.push_back(stringInSet(COLUMN_A));
   children.push_back(intBetween(COLUMN_B));
   const Or or_expression(std::move(children));
   EXPECT_EQ(asSet(or_expression.freeIUs()), (std::set{COLUMN_A, COLUMN_B}));
}

TEST(FreeIUs, andUnionsChildren) {
   ScalarExpressionVector children;
   children.push_back(stringInSet(COLUMN_A));
   children.push_back(isNull(COLUMN_C));
   const And and_expression(std::move(children));
   EXPECT_EQ(asSet(and_expression.freeIUs()), (std::set{COLUMN_A, COLUMN_C}));
}

TEST(FreeIUs, nofUnionsChildren) {
   ScalarExpressionVector children;
   children.push_back(intBetween(COLUMN_B));
   children.push_back(isNull(COLUMN_C));
   const NOf nof_expression(std::move(children), /*number_of_matchers=*/1, /*match_exactly=*/false);
   EXPECT_EQ(asSet(nof_expression.freeIUs()), (std::set{COLUMN_B, COLUMN_C}));
}

TEST(FreeIUs, nestedBooleanCompositionListsEveryOccurrenceInOrder) {
   // And([ Or([ A, B ]), NOf([ C ], 1), Negation(A) ])
   ScalarExpressionVector or_children;
   or_children.push_back(stringInSet(COLUMN_A));
   or_children.push_back(intBetween(COLUMN_B));

   ScalarExpressionVector nof_children;
   nof_children.push_back(isNull(COLUMN_C));

   ScalarExpressionVector and_children;
   and_children.push_back(std::make_unique<Or>(std::move(or_children)));
   and_children.push_back(
      std::make_unique<NOf>(
         std::move(nof_children),
         /*number_of_matchers=*/1,
         /*match_exactly=*/false
      )
   );
   and_children.push_back(std::make_unique<Negation>(isNull(COLUMN_A)));

   const And and_expression(std::move(and_children));

   // And/Or/NOf concatenate the columns of their children and Negation forwards its child's, so
   // every occurrence appears, in order: A and B via Or, C via NOf, and A again via Negation.
   EXPECT_EQ(and_expression.freeIUs(), (std::vector{COLUMN_A, COLUMN_B, COLUMN_C, COLUMN_A}));
}

}  // namespace rhydb::query_engine::scalar_expressions
