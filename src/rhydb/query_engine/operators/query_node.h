#pragma once

#include <map>
#include <memory>
#include <string_view>
#include <vector>

#include <arrow/acero/exec_plan.h>
#include <arrow/result.h>
#include <nlohmann/json_fwd.hpp>

#include "rhydb/common/panic.h"
#include "rhydb/config/runtime_config.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::scalar_expressions {
class ScalarExpression;
}  // namespace rhydb::query_engine::scalar_expressions

namespace rhydb::query_engine::operators {

enum class NodeKind : uint8_t {
   AGGREGATE,
   PROJECT,
   MAP,
   ORDER_BY,
   ORDER_BY_WITH_LIMIT,
   FETCH,
   FILTER,
   UNRESOLVED_MUTATIONS_NUCLEOTIDE,
   UNRESOLVED_MUTATIONS_AMINO_ACID,
   UNRESOLVED_INSERTIONS_NUCLEOTIDE,
   UNRESOLVED_INSERTIONS_AMINO_ACID,
   UNRESOLVED_MOST_RECENT_COMMON_ANCESTOR,
   UNRESOLVED_PHYLO_SUBTREE,
   MUTATIONS_NUCLEOTIDE,
   MUTATIONS_AMINO_ACID,
   INSERTIONS_NUCLEOTIDE,
   INSERTIONS_AMINO_ACID,
   MOST_RECENT_COMMON_ANCESTOR,
   PHYLO_SUBTREE,
   TABLE_SCAN,
   COUNT_FILTER,
   UNION_ALL,
   JOIN,
   SCHEMA,
   TABLES_LIST,
   TABLE_LITERAL,
   BITMAP_AGGREGATION,
   TRANSITIVE_CLOSURE,
   WITH_ORDINALITY,
};

class QueryNode {
  public:
   virtual ~QueryNode() = default;

   /// Translate this node (including its sub-nodes) to `arrow::acero` nodes and add them to an
   /// existing `ExecPlan`. Returns the top `ExecNode*` within that plan.
   [[nodiscard]] virtual arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const = 0;

   [[nodiscard]] virtual std::vector<schema::ColumnIdentifier> getOutputSchema() const = 0;

   [[nodiscard]] virtual NodeKind kind() const = 0;

   /// Serializes this node (and its children) into a JSON representation that can be
   /// displayed elsewhere for debugging or query-plan inspection.
   [[nodiscard]] virtual nlohmann::json toJson() const = 0;

  protected:
   /// Checks that this node only references columns that its input provides, with the same name and
   /// type: the output of the child a column is read from, or, for a node reading a storage table
   /// directly, that table. Panics at the first column that is not provided. Does not look at the
   /// nodes below: every node checks itself whenever it is built or edited (see
   /// `verifyColumnReferencesInDebugBuilds`), and the children it is given were checked before.
   virtual void verifyColumnReferences() const = 0;

   /// Calls `verifyColumnReferences` in debug builds (which the unit tests use). Every constructor
   /// and every method editing a node calls this last, so that the code making a node inconsistent
   /// fails right there instead of during execution.
   void verifyColumnReferencesInDebugBuilds() const {
      if constexpr (RHYDB_DEBUG_ASSERTIONS) {
         verifyColumnReferences();
      }
   }
};

using QueryNodePtr = std::unique_ptr<QueryNode>;

/// A node reading the output of one child. Its data is private: the child is only readable, and a
/// node is edited only through its own methods, so that each edit is explicit.
class UnaryNode : public QueryNode {
  public:
   [[nodiscard]] const QueryNode& child() const { return *child_; }

   /// Takes the child out of this node, e.g. to transform it and put it back with `setChild`. Until
   /// then, this node has no child: it may only be given one or be destroyed.
   [[nodiscard]] QueryNodePtr releaseChild() { return std::move(child_); }

   void setChild(QueryNodePtr child) {
      child_ = std::move(child);
      verifyColumnReferencesInDebugBuilds();
   }

  protected:
   explicit UnaryNode(QueryNodePtr child)
       : child_(std::move(child)) {}

  private:
   QueryNodePtr child_;
};

/// A node reading the outputs of two children, see UnaryNode.
class BinaryNode : public QueryNode {
  public:
   [[nodiscard]] const QueryNode& left() const { return *left_; }

   [[nodiscard]] const QueryNode& right() const { return *right_; }

   /// Takes the left child out of this node, see `UnaryNode::releaseChild`
   [[nodiscard]] QueryNodePtr releaseLeft() { return std::move(left_); }

   /// Takes the right child out of this node, see `UnaryNode::releaseChild`
   [[nodiscard]] QueryNodePtr releaseRight() { return std::move(right_); }

   /// Replaces both children at once, as they are often only consistent with each other together
   void setChildren(QueryNodePtr left, QueryNodePtr right) {
      left_ = std::move(left);
      right_ = std::move(right);
      verifyColumnReferencesInDebugBuilds();
   }

  protected:
   BinaryNode(QueryNodePtr left, QueryNodePtr right)
       : left_(std::move(left)),
         right_(std::move(right)) {}

  private:
   QueryNodePtr left_;
   QueryNodePtr right_;
};

[[nodiscard]] std::string_view nodeKindToString(NodeKind kind);

[[nodiscard]] nlohmann::json columnToJson(const schema::ColumnIdentifier& column);

[[nodiscard]] nlohmann::json columnsToJson(const std::vector<schema::ColumnIdentifier>& columns);

/// Panics, naming `node`, unless `available` contains `column`. See
/// `QueryNode::verifyColumnReferences`.
void verifyColumnProvided(
   const QueryNode& node,
   const schema::ColumnIdentifier& column,
   const std::vector<schema::ColumnIdentifier>& available
);

/// verifyColumnProvided for each of `columns`
void verifyColumnsProvided(
   const QueryNode& node,
   const std::vector<schema::ColumnIdentifier>& columns,
   const std::vector<schema::ColumnIdentifier>& available
);

/// verifyColumnProvided for each column `expression` references
void verifyColumnsProvided(
   const QueryNode& node,
   const scalar_expressions::ScalarExpression& expression,
   const std::vector<schema::ColumnIdentifier>& available
);

/// The columns a node may reference in the output of its input `child`, see
/// `QueryNode::verifyColumnReferences`.
[[nodiscard]] std::vector<schema::ColumnIdentifier> referenceableColumns(const QueryNode& child);

/// The columns a filter evaluated directly on `table` may reference, see
/// `QueryNode::verifyColumnReferences`.
[[nodiscard]] std::vector<schema::ColumnIdentifier> filterableColumns(const storage::Table& table);

}  // namespace rhydb::query_engine::operators
