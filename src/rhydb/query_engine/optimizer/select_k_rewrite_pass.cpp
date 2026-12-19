#include "rhydb/query_engine/optimizer/select_k_rewrite_pass.h"

#include <memory>
#include <utility>

#include "rhydb/query_engine/operators/fetch_node.h"
#include "rhydb/query_engine/operators/order_by_node.h"
#include "rhydb/query_engine/operators/order_by_with_limit_node.h"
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
   return node.count().has_value() && node.offset().value_or(0) == 0 &&
          node.child().kind() == operators::NodeKind::WITH_ORDINALITY;
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr SelectKRewritePass::operator()(operators::FetchNode& node) {
   if (pushableBelowOrdinality(node)) {
      // Turn Fetch(WithOrdinality(child)) into WithOrdinality(Fetch(child)) and recurse on the
      // pushed-down fetch so it can combine with an underlying order-by.
      auto ordinality = node.releaseChild();
      auto& ordinality_node = static_cast<operators::WithOrdinalityNode&>(*ordinality);
      ordinality_node.setChild(
         std::make_unique<operators::FetchNode>(
            ordinality_node.releaseChild(), node.count(), node.offset()
         )
      );
      propagateToChild(ordinality_node);
      return ordinality;
   }

   propagateToChild(node);

   // select_k needs a bounded number of rows to keep; an offset-only fetch has none.
   if (!node.count().has_value()) {
      return nullptr;
   }
   if (node.child().kind() != operators::NodeKind::ORDER_BY) {
      return nullptr;
   }
   const auto& order_by = static_cast<const operators::OrderByNode&>(node.child());

   // An order-by with neither sort fields nor a randomize seed performs no ordering at all, so
   // there is nothing to combine. A randomize seed (with or without fields) is fine: the combined
   // node applies the same random-hash top-k.
   if (order_by.fields().empty() && !order_by.randomizeSeed().has_value()) {
      return nullptr;
   }

   auto order_by_owner = node.releaseChild();
   auto& owned_order_by = static_cast<operators::OrderByNode&>(*order_by_owner);
   return std::make_unique<operators::OrderByWithLimitNode>(
      owned_order_by.releaseChild(),
      owned_order_by.fields(),
      node.count().value(),
      node.offset(),
      owned_order_by.randomizeSeed()
   );
}

}  // namespace rhydb::query_engine::optimizer
