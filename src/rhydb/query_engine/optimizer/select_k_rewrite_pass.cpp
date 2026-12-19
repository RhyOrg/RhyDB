#include "rhydb/query_engine/optimizer/select_k_rewrite_pass.h"

#include <memory>
#include <utility>

#include "rhydb/query_engine/operators/fetch_node.h"
#include "rhydb/query_engine/operators/order_by_node.h"
#include "rhydb/query_engine/operators/order_by_with_limit_node.h"
#include "rhydb/query_engine/operators/project_node.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/operators/with_ordinality_node.h"

namespace rhydb::query_engine::optimizer {

namespace {

// `withOrdinality` numbers the rows that reach it, so `limit(k)` (without an offset) above it keeps
// the rows numbered 1..k; numbering those same rows after the limit gives the identical result.
// Swapping the two lets the fetch sit directly on an `order`, so it can be rewritten into a top-k.
// An offset would change which rows survive the limit (and thus which rows get numbered), so this
// only applies when the fetch keeps a prefix.
bool pushableBelowOrdinality(const operators::FetchNode& node) {
   return node.count.has_value() && node.offset.value_or(0) == 0 &&
          node.child->kind() == operators::NodeKind::WITH_ORDINALITY;
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr SelectKRewritePass::operator()(operators::FetchNode& node) {
   // A projection neither drops nor reorders rows, so a fetch (with or without an offset) selects
   // the same rows below it. Turn Fetch(Project(child)) into Project(Fetch(child)) and recurse on
   // the pushed-down fetch so it can combine with an underlying order-by.
   if (node.child->kind() == operators::NodeKind::PROJECT) {
      auto project = std::move(node.child);
      auto& project_node = static_cast<operators::ProjectNode&>(*project);
      project_node.child = std::make_unique<operators::FetchNode>(
         std::move(project_node.child), node.count, node.offset
      );
      propagateToNode(project_node.child);
      return project;
   }

   if (pushableBelowOrdinality(node)) {
      // Turn Fetch(WithOrdinality(child)) into WithOrdinality(Fetch(child)) and recurse on the
      // pushed-down fetch so it can combine with an underlying order-by.
      auto ordinality = std::move(node.child);
      auto& ordinality_node = static_cast<operators::WithOrdinalityNode&>(*ordinality);
      ordinality_node.child = std::make_unique<operators::FetchNode>(
         std::move(ordinality_node.child), node.count, node.offset
      );
      propagateToNode(ordinality_node.child);
      return ordinality;
   }

   propagateToNode(node.child);

   // select_k needs a bounded number of rows to keep; an offset-only fetch has none.
   if (!node.count.has_value()) {
      return nullptr;
   }
   if (node.child->kind() != operators::NodeKind::ORDER_BY) {
      return nullptr;
   }
   auto& order_by = static_cast<operators::OrderByNode&>(*node.child);

   // An order-by with neither sort fields nor a randomize seed performs no ordering at all, so
   // there is nothing to combine. A randomize seed (with or without fields) is fine: the combined
   // node applies the same random-hash top-k.
   if (order_by.fields.empty() && !order_by.randomize_seed.has_value()) {
      return nullptr;
   }

   return std::make_unique<operators::OrderByWithLimitNode>(
      std::move(order_by.child),
      std::move(order_by.fields),
      node.count.value(),
      node.offset,
      order_by.randomize_seed
   );
}

}  // namespace rhydb::query_engine::optimizer
