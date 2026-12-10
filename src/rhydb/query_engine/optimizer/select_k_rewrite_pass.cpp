#include "rhydb/query_engine/optimizer/select_k_rewrite_pass.h"

#include <memory>
#include <utility>

#include "rhydb/query_engine/operators/fetch_node.h"
#include "rhydb/query_engine/operators/order_by_node.h"
#include "rhydb/query_engine/operators/order_by_with_limit_node.h"
#include "rhydb/query_engine/operators/query_node.h"

namespace rhydb::query_engine::optimizer {

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr SelectKRewritePass::operator()(operators::FetchNode& node) {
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
