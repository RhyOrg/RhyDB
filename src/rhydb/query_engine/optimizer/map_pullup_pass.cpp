#include "rhydb/query_engine/optimizer/map_pullup_pass.h"

#include <algorithm>
#include <cstddef>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "rhydb/query_engine/operators/fetch_node.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/operators/order_by_node.h"
#include "rhydb/query_engine/operators/project_node.h"
#include "rhydb/query_engine/scalar_expressions/at.h"
#include "rhydb/query_engine/scalar_expressions/bitwise_xor.h"
#include "rhydb/query_engine/scalar_expressions/cast.h"
#include "rhydb/query_engine/scalar_expressions/coalesce.h"
#include "rhydb/query_engine/scalar_expressions/concat.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/hash.h"
#include "rhydb/query_engine/scalar_expressions/iso_week.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/query_engine/scalar_expressions/zstd_decompress_scalar.h"

namespace rhydb::query_engine::optimizer {

namespace {

using scalar_expressions::At;
using scalar_expressions::BitwiseXor;
using scalar_expressions::Cast;
using scalar_expressions::Coalesce;
using scalar_expressions::Concat;
using scalar_expressions::FieldRef;
using scalar_expressions::Hash;
using scalar_expressions::IsoWeek;
using scalar_expressions::ScalarExpression;
using scalar_expressions::ZstdDecompressScalar;

std::unique_ptr<ScalarExpression> substituteColumns(
   const ScalarExpression& expression,
   const std::unordered_map<std::string, const ScalarExpression*>& produced
);

/// `substituteColumns` for an expression with a `left` and a `right` operand. Returns nullptr if
/// either operand cannot be inlined.
template <typename BinaryExpression>
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> substituteBinaryOperands(
   const BinaryExpression& expression,
   const std::unordered_map<std::string, const ScalarExpression*>& produced
) {
   auto left = substituteColumns(*expression.left, produced);
   auto right = substituteColumns(*expression.right, produced);
   if (left == nullptr || right == nullptr) {
      return nullptr;
   }
   return std::make_unique<BinaryExpression>(std::move(left), std::move(right));
}

/// Rebuilds `expression` with every `FieldRef` to a column in `produced` replaced by a clone of
/// that column's defining expression, inlining a lower map's assignments into an upper map's
/// expression.
///
/// Returns nullptr when the expression cannot be safely inlined — it references a produced column
/// through a construct this function does not know how to rewrite (e.g. an `Equals` or another
/// predicate that stores bare column identifiers) — in which case the caller must decline the
/// merge. A leaf constant, or any expression that references none of the produced columns, is
/// cloned unchanged; recognising "references no produced column" via `freeIUs()` keeps this robust
/// to expression kinds (new literal types, predicates) it has no explicit case for.
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> substituteColumns(
   const ScalarExpression& expression,
   const std::unordered_map<std::string, const ScalarExpression*>& produced
) {
   using Kind = ScalarExpression::Kind;
   switch (expression.kind()) {
      case Kind::FIELD_REF: {
         const auto& field_ref = static_cast<const FieldRef&>(expression);
         const auto replacement = produced.find(field_ref.column.name);
         return replacement != produced.end() ? replacement->second->clone() : expression.clone();
      }
      case Kind::AT: {
         const auto& at_expression = static_cast<const At&>(expression);
         auto input = substituteColumns(*at_expression.input, produced);
         return input == nullptr ? nullptr
                                 : std::make_unique<At>(std::move(input), at_expression.position);
      }
      case Kind::ISO_WEEK: {
         const auto& iso_week = static_cast<const IsoWeek&>(expression);
         auto input = substituteColumns(*iso_week.input, produced);
         return input == nullptr ? nullptr : std::make_unique<IsoWeek>(std::move(input));
      }
      case Kind::HASH: {
         const auto& hash = static_cast<const Hash&>(expression);
         auto input = substituteColumns(*hash.input, produced);
         return input == nullptr ? nullptr : std::make_unique<Hash>(std::move(input));
      }
      case Kind::BITWISE_XOR:
         return substituteBinaryOperands(static_cast<const BitwiseXor&>(expression), produced);
      case Kind::CAST: {
         const auto& cast = static_cast<const Cast&>(expression);
         auto input = substituteColumns(*cast.input, produced);
         return input == nullptr ? nullptr
                                 : std::make_unique<Cast>(std::move(input), cast.target_type);
      }
      case Kind::CONCAT:
         return substituteBinaryOperands(static_cast<const Concat&>(expression), produced);
      case Kind::COALESCE:
         return substituteBinaryOperands(static_cast<const Coalesce&>(expression), produced);
      case Kind::ZSTD_DECOMPRESS_SCALAR: {
         const auto& zstd = static_cast<const ZstdDecompressScalar&>(expression);
         auto input = substituteColumns(*zstd.input, produced);
         return input == nullptr ? nullptr
                                 : std::make_unique<ZstdDecompressScalar>(
                                      std::move(input), zstd.dictionary_string
                                   );
      }
      default:
         // Any other expression: we cannot rewrite its column references, so keeping it is only
         // safe when it references none of the produced columns. Otherwise decline the merge.
         for (const auto& free_iu : expression.freeIUs()) {
            if (produced.contains(free_iu.name)) {
               return nullptr;
            }
         }
         return expression.clone();
   }
}

/// `Fetch(Map(child))` → `Map(Fetch(child))`. A FetchNode only limits/offsets rows and references
/// no columns, so the swap is always valid. Returns the MapNode, now owning the FetchNode.
operators::QueryNodePtr pullMapAboveFetch(
   operators::QueryNodePtr map_owner,
   const operators::FetchNode& fetch
) {
   auto& map = static_cast<operators::MapNode&>(*map_owner);
   map.setChild(
      std::make_unique<operators::FetchNode>(map.releaseChild(), fetch.count(), fetch.offset())
   );
   return map_owner;
}

/// Whether `OrderBy(Map(child))` may become `Map(OrderBy(child))`: only when no order-by field
/// references a column the MapNode produces. Otherwise the OrderBy below would sort on a different
/// value (a replaced column) or a column that does not exist yet (a newly added one).
bool canPullMapAboveOrderBy(const operators::MapNode& map, const operators::OrderByNode& order_by) {
   std::unordered_set<std::string> produced_columns;
   for (const auto& assignment : map.assignments()) {
      produced_columns.insert(assignment.output_column.name);
   }
   return std::ranges::none_of(order_by.fields(), [&](const auto& field) {
      return produced_columns.contains(field.field.name);
   });
}

/// `OrderBy(Map(child))` → `Map(OrderBy(child))`; the caller checks `canPullMapAboveOrderBy`.
/// Returns the MapNode, now owning a new OrderByNode with `order_by`'s fields.
operators::QueryNodePtr pullMapAboveOrderBy(
   operators::QueryNodePtr map_owner,
   const operators::OrderByNode& order_by
) {
   auto& map = static_cast<operators::MapNode&>(*map_owner);
   map.setChild(
      std::make_unique<operators::OrderByNode>(
         map.releaseChild(), order_by.fields(), order_by.randomizeSeed()
      )
   );
   return map_owner;
}

/// The MapNode directly below a ProjectNode `node`, or nullptr when `node` is not a ProjectNode
/// over a MapNode. A FetchNode or OrderByNode above such a projection is moved below it, so the
/// MapNode can be pulled above it in turn:
///
/// ```
/// P(Project(M(child)))  →  Project(M(P(child)))
/// ```
///
/// Swapping P and the projection is valid because the projection neither changes nor reorders
/// rows, and every column P references is an output of the projection and hence also available
/// below it. The projection stays on top, so the output schema (and column order) is unchanged.
const operators::MapNode* mapBelowProject(const operators::QueryNode& node) {
   if (node.kind() != operators::NodeKind::PROJECT) {
      return nullptr;
   }
   const auto& project = static_cast<const operators::ProjectNode&>(node);
   if (project.child().kind() != operators::NodeKind::MAP) {
      return nullptr;
   }
   return &static_cast<const operators::MapNode&>(project.child());
}

/// Replaces the child of the ProjectNode `project_owner` by `pull(child)`, returning the
/// ProjectNode
template <typename Pull>
operators::QueryNodePtr pullBelowProject(operators::QueryNodePtr project_owner, const Pull& pull) {
   auto& project = static_cast<operators::ProjectNode&>(*project_owner);
   project.setChild(pull(project.releaseChild()));
   return project_owner;
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr MapPullupPass::operator()(operators::FetchNode& node) {
   propagateToChild(node);

   if (node.child().kind() == operators::NodeKind::MAP) {
      return pullMapAboveFetch(node.releaseChild(), node);
   }
   if (mapBelowProject(node.child()) != nullptr) {
      return pullBelowProject(node.releaseChild(), [&](operators::QueryNodePtr map_owner) {
         return pullMapAboveFetch(std::move(map_owner), node);
      });
   }
   return nullptr;
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr MapPullupPass::operator()(operators::OrderByNode& node) {
   propagateToChild(node);

   if (node.child().kind() == operators::NodeKind::MAP) {
      if (!canPullMapAboveOrderBy(static_cast<const operators::MapNode&>(node.child()), node)) {
         return nullptr;
      }
      return pullMapAboveOrderBy(node.releaseChild(), node);
   }
   if (const auto* map = mapBelowProject(node.child())) {
      if (!canPullMapAboveOrderBy(*map, node)) {
         return nullptr;
      }
      return pullBelowProject(node.releaseChild(), [&](operators::QueryNodePtr map_owner) {
         return pullMapAboveOrderBy(std::move(map_owner), node);
      });
   }
   return nullptr;
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr MapPullupPass::operator()(operators::MapNode& node) {
   // Merge child-first, so a chain of maps collapses bottom-up into `node`'s child before we merge.
   propagateToChild(node);

   if (node.child().kind() != operators::NodeKind::MAP) {
      return nullptr;
   }
   const auto& lower = static_cast<const operators::MapNode&>(node.child());

   // The columns the lower map produces, mapped to their defining expressions: an upper expression
   // referencing one of these reads the lower map's computed value, so it must be inlined.
   std::unordered_map<std::string, const ScalarExpression*>
      lower_produced_expressions_by_output_name;
   for (const auto& assignment : lower.assignments()) {
      lower_produced_expressions_by_output_name.emplace(
         assignment.output_column.name, assignment.expression.get()
      );
   }

   // Inline lower-produced columns into the upper expressions up front. If any expression cannot be
   // safely rewritten, decline the merge and leave both maps untouched (nothing has been moved
   // yet).
   std::vector<std::unique_ptr<ScalarExpression>> substituted_expressions;
   substituted_expressions.reserve(node.assignments().size());
   for (const auto& assignment : node.assignments()) {
      auto expression =
         substituteColumns(*assignment.expression, lower_produced_expressions_by_output_name);
      if (expression == nullptr) {
         return nullptr;
      }
      substituted_expressions.push_back(std::move(expression));
   }

   std::unordered_set<std::string> upper_outputs;
   for (const auto& assignment : node.assignments()) {
      upper_outputs.insert(assignment.output_column.name);
   }

   auto lower_owner = node.releaseChild();
   auto& lower_map = static_cast<operators::MapNode&>(*lower_owner);
   auto lower_assignments = lower_map.releaseAssignments();
   std::vector<operators::MapNode::Assignment> merged;
   merged.reserve(lower_assignments.size() + node.assignments().size());
   // Keep the lower map's assignments the upper map does not overwrite: they are lower-produced
   // columns the upper map passes through, and they read the (now shared) grandchild directly.
   for (auto& assignment : lower_assignments) {
      if (!upper_outputs.contains(assignment.output_column.name)) {
         merged.push_back(std::move(assignment));
      }
   }
   // The upper map's assignments, with references to lower-produced columns now inlined.
   for (size_t i = 0; i < node.assignments().size(); ++i) {
      merged.push_back({
         .output_column = node.assignments()[i].output_column,
         .expression = std::move(substituted_expressions[i]),
      });
   }

   return std::make_unique<operators::MapNode>(lower_map.releaseChild(), std::move(merged));
}

}  // namespace rhydb::query_engine::optimizer
