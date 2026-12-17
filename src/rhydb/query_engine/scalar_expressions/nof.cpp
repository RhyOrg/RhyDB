#include "rhydb/query_engine/scalar_expressions/nof.h"

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <arrow/compute/api.h>

#include "rhydb/common/string_utils.h"
#include "rhydb/query_engine/exec_node/n_of_expression.h"
#include "rhydb/query_engine/filter/operators/complement.h"
#include "rhydb/query_engine/filter/operators/empty.h"
#include "rhydb/query_engine/filter/operators/full.h"
#include "rhydb/query_engine/filter/operators/intersection.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/threshold.h"
#include "rhydb/query_engine/filter/operators/union.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/scalar_expressions/and.h"
#include "rhydb/query_engine/scalar_expressions/negation.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"

namespace {

using rhydb::query_engine::filter::operators::Complement;
using rhydb::query_engine::filter::operators::Empty;
using rhydb::query_engine::filter::operators::Full;
using rhydb::query_engine::filter::operators::Intersection;
using rhydb::query_engine::filter::operators::Operator;
using rhydb::query_engine::filter::operators::OperatorVector;
using rhydb::query_engine::filter::operators::Threshold;
using rhydb::query_engine::filter::operators::Union;
using rhydb::storage::column::RowLayout;

/// Rewriting exactly-n-of duplicates its children (see `NOf::rewriteToNonExact`), so that the
/// filter doubles with every nesting level. Children larger than this are not duplicated, which
/// bounds the work of rewriting and compiling nested exactly-n-of.
constexpr size_t MAX_DUPLICATED_NODE_COUNT = 10'000;

void checkDuplicatedNodeCount(size_t node_count) {
   CHECK_RHYDB_QUERY(
      node_count <= MAX_DUPLICATED_NODE_COUNT,
      "The filter is too large: an exactly-n-of expression (nOf with matchExactly:=true) expands "
      "to more than {} nodes. Reduce the nesting of exactly-n-of expressions.",
      MAX_DUPLICATED_NODE_COUNT
   );
}

std::unique_ptr<Operator> handleTrivialCases(
   const int updated_number_of_matchers,
   OperatorVector& non_negated_child_operators,
   OperatorVector& negated_child_operators,
   const RowLayout& row_layout
) {
   const int child_operator_count =
      static_cast<int>(non_negated_child_operators.size() + negated_child_operators.size());

   if (updated_number_of_matchers > child_operator_count) {
      return std::make_unique<Empty>(row_layout);
   }
   if (updated_number_of_matchers <= 0) {
      return std::make_unique<Full>(row_layout);
   }
   if (updated_number_of_matchers == 1 && child_operator_count == 1) {
      if (negated_child_operators.empty()) {
         return std::move(non_negated_child_operators[0]);
      }
      return std::make_unique<Complement>(std::move(negated_child_operators[0]), row_layout);
   }
   return nullptr;
}

std::unique_ptr<Operator> handleAndCase(
   OperatorVector& non_negated_child_operators,
   OperatorVector& negated_child_operators,
   const RowLayout& row_layout
) {
   if (non_negated_child_operators.empty()) {
      std::unique_ptr<Union> union_ret =
         std::make_unique<Union>(std::move(negated_child_operators), row_layout);
      return std::make_unique<Complement>(std::move(union_ret), row_layout);
   }
   return std::make_unique<Intersection>(
      std::move(non_negated_child_operators), std::move(negated_child_operators), row_layout
   );
}

std::unique_ptr<Operator> handleOrCase(
   OperatorVector& non_negated_child_operators,
   OperatorVector& negated_child_operators,
   const RowLayout& row_layout
) {
   if (negated_child_operators.empty()) {
      return std::make_unique<Union>(std::move(non_negated_child_operators), row_layout);
   }
   /// De'Morgan if at least one negated
   std::unique_ptr<Intersection> intersection_ret = std::make_unique<Intersection>(
      std::move(negated_child_operators), std::move(non_negated_child_operators), row_layout
   );
   return std::make_unique<Complement>(std::move(intersection_ret), row_layout);
}

std::unique_ptr<Operator> toOperator(
   const int updated_number_of_matchers,
   OperatorVector&& non_negated_child_operators,
   OperatorVector&& negated_child_operators,
   const RowLayout& row_layout
) {
   auto tmp = handleTrivialCases(
      updated_number_of_matchers, non_negated_child_operators, negated_child_operators, row_layout
   );
   if (tmp) {
      return tmp;
   }

   const int child_operator_count =
      static_cast<int>(non_negated_child_operators.size() + negated_child_operators.size());

   if (updated_number_of_matchers == child_operator_count) {
      return handleAndCase(non_negated_child_operators, negated_child_operators, row_layout);
   }
   if (updated_number_of_matchers == 1) {
      return handleOrCase(non_negated_child_operators, negated_child_operators, row_layout);
   }
   return std::make_unique<Threshold>(
      std::move(non_negated_child_operators),
      std::move(negated_child_operators),
      updated_number_of_matchers,
      /*match_exactly=*/false,
      row_layout
   );
}

}  // namespace

namespace rhydb::query_engine::scalar_expressions {

NOf::NOf(ScalarExpressionVector&& children, int number_of_matchers, bool match_exactly)
    : children(std::move(children)),
      number_of_matchers(number_of_matchers),
      match_exactly(match_exactly) {}

std::string NOf::toString() const {
   std::string res;
   if (match_exactly) {
      res = "[exactly-" + std::to_string(number_of_matchers) + "-of:";
   } else {
      res = "[" + std::to_string(number_of_matchers) + "-of:";
   }
   res += joinWithLimit(children);
   res += ']';
   return res;
}

std::vector<schema::ColumnIdentifier> NOf::freeIUs() const {
   std::vector<schema::ColumnIdentifier> result;
   for (const auto& child : children) {
      for (auto& column : child->freeIUs()) {
         result.push_back(std::move(column));
      }
   }
   return result;
}

arrow::Result<arrow::compute::Expression> NOf::toArrowExpression() const {
   std::vector<arrow::compute::Expression> child_expressions;
   child_expressions.reserve(children.size());
   for (const auto& child : children) {
      ARROW_ASSIGN_OR_RAISE(auto child_expression, child->toArrowExpression());
      child_expressions.push_back(std::move(child_expression));
   }
   // A single call that takes each child once: expanding exactly-n into `atLeast(n) &&
   // !atLeast(n + 1)` would evaluate the children several times, exponentially often when nested
   return exec_node::NOfExpression::make(
      std::move(child_expressions), number_of_matchers, match_exactly
   );
}

std::tuple<OperatorVector, OperatorVector, int> NOf::mapChildExpressions(
   const storage::Table& table,
   int at_least,
   bool with_null_rows
) const {
   OperatorVector child_operators;
   child_operators.reserve(children.size());
   for (const auto& child_expression : children) {
      child_operators.push_back(child_expression->compile(table, with_null_rows));
   }

   OperatorVector non_negated_child_operators;
   OperatorVector negated_child_operators;
   int updated_number_of_matchers = at_least;

   for (auto& child_operator : child_operators) {
      if (child_operator->type() == filter::operators::EMPTY) {
         continue;
      }
      if (child_operator->type() == filter::operators::FULL) {
         updated_number_of_matchers--;
         continue;
      }
      if (child_operator->type() == filter::operators::COMPLEMENT) {
         auto canceled_negation = Operator::negate(std::move(child_operator));
         negated_child_operators.emplace_back(std::move(canceled_negation));
         continue;
      }
      non_negated_child_operators.push_back(std::move(child_operator));
   }
   return std::tuple<OperatorVector, OperatorVector, int>{
      std::move(non_negated_child_operators),
      std::move(negated_child_operators),
      updated_number_of_matchers,
   };
}

ScalarExpressionVector NOf::rewriteChildren(
   const storage::Table& table,
   ScalarExpression::AmbiguityMode mode
) const {
   ScalarExpressionVector rewritten_children;
   rewritten_children.reserve(children.size());
   for (const auto& child : children) {
      rewritten_children.push_back(child->rewrite(table, mode));
   }
   return rewritten_children;
}

/// Exactly-n is `atLeast(n) && !atLeast(n + 1)`: true where exactly n children are true and none is
/// null, false where more than n are true or fewer than n are true or null, and null otherwise.
std::unique_ptr<ScalarExpression> NOf::rewriteToNonExact(
   const storage::Table& table,
   ScalarExpression::AmbiguityMode mode
) const {
   ScalarExpressionVector at_least_k_children;
   at_least_k_children.reserve(children.size());
   size_t node_count = 0;
   for (const auto& child : children) {
      at_least_k_children.push_back(child->rewrite(table, mode));
      // Checked after every child, so that wide expressions are rejected before all their
      // children are rewritten
      node_count += at_least_k_children.back()->nodeCount();
      checkDuplicatedNodeCount(node_count);
   }
   ScalarExpressionVector at_least_k_plus_one_children;
   at_least_k_plus_one_children.reserve(at_least_k_children.size());
   for (const auto& child : at_least_k_children) {
      at_least_k_plus_one_children.push_back(child->clone());
   }
   auto at_least_k = std::make_unique<NOf>(
      std::move(at_least_k_children),
      this->number_of_matchers,
      /*match_exactly=*/false
   );
   auto at_least_k_plus_one = std::make_unique<NOf>(
      std::move(at_least_k_plus_one_children),
      this->number_of_matchers + 1,
      /*match_exactly=*/false
   );
   ScalarExpressionVector and_children;
   and_children.push_back(std::move(at_least_k));
   and_children.push_back(std::make_unique<Negation>(std::move(at_least_k_plus_one)));
   return std::make_unique<And>(std::move(and_children));
}

std::unique_ptr<ScalarExpression> NOf::rewrite(
   const storage::Table& table,
   AmbiguityMode mode
) const {
   // Exact NOf is always rewritten away: ambiguity modes cannot easily be mapped through it, and
   // compiling it directly would compile its children twice per nesting level
   if (match_exactly) {
      if (std::cmp_less(number_of_matchers, children.size())) {
         return rewriteToNonExact(table, mode);
      }
      // No more than all children can be true, so exactly n of them is at least n of them
      return std::make_unique<NOf>(
         rewriteChildren(table, mode), number_of_matchers, /*match_exactly=*/false
      );
   }

   return std::make_unique<NOf>(rewriteChildren(table, mode), number_of_matchers, match_exactly);
}

std::unique_ptr<Operator> NOf::compileAtLeast(
   const storage::Table& table,
   int at_least,
   bool with_null_rows
) const {
   auto [non_negated_child_operators, negated_child_operators, updated_number_of_matchers] =
      mapChildExpressions(table, at_least, with_null_rows);
   return toOperator(
      updated_number_of_matchers,
      std::move(non_negated_child_operators),
      std::move(negated_child_operators),
      table.row_layout
   );
}

std::unique_ptr<Operator> NOf::compile(const storage::Table& table, bool with_null_rows) const {
   // At-least-n is true where at least n children are true, and true or null where at least n
   // children are true or null
   if (!match_exactly) {
      return compileAtLeast(table, number_of_matchers, with_null_rows);
   }
   // Exactly-n is rewritten to `atLeast(n) && !atLeast(n + 1)`. Compiling it here directly would
   // compile each child twice, once per `atLeast`, which is exponential in the nesting depth even
   // where the compiled filter folds to a constant.
   return rewrite(table, NONE)->compile(table, with_null_rows);
}

}  // namespace rhydb::query_engine::scalar_expressions
