#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

#include <arrow/acero/options.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rhydb/common/panic.h"
#include "rhydb/query_engine/operators/filter_node.h"
#include "rhydb/query_engine/operators/join_node.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/operators/project_node.h"
#include "rhydb/query_engine/operators/table_literal_node.h"
#include "rhydb/query_engine/operators/table_scan_node.h"
#include "rhydb/query_engine/operators/test_table.test.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/is_null.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/schema/database_schema.h"

// A node checks its column references whenever it is built or edited, in debug builds.

namespace operators = rhydb::query_engine::operators;
namespace scalar_expressions = rhydb::query_engine::scalar_expressions;

using rhydb::schema::ColumnIdentifier;
using rhydb::schema::DataType;

namespace {

using testing::HasSubstr;
using testing::ThrowsMessage;

const ColumnIdentifier PRIMARY_KEY{.name = "id", .type = DataType::STRING};
const ColumnIdentifier COUNTRY{.name = "country", .type = DataType::STRING};

/// A scan of a table that has only the column `id`
std::unique_ptr<operators::TableScanNode> makeScan(
   std::unique_ptr<scalar_expressions::ScalarExpression> filter,
   std::vector<ColumnIdentifier> fields
) {
   return std::make_unique<operators::TableScanNode>(
      operators::test::tableWithColumns({}), std::move(filter), std::move(fields)
   );
}

/// A leaf providing `columns`; only its output schema matters here
operators::QueryNodePtr makeInput(std::vector<ColumnIdentifier> columns) {
   return std::make_unique<operators::TableLiteralNode>(std::move(columns), nullptr);
}

std::vector<operators::MapNode::Assignment> copyOf(const ColumnIdentifier& column) {
   std::vector<operators::MapNode::Assignment> assignments;
   assignments.push_back({
      .output_column = {.name = "copy", .type = column.type},
      .expression = std::make_unique<scalar_expressions::FieldRef>(column),
   });
   return assignments;
}

class VerifyColumnReferences : public ::testing::Test {
  protected:
   void SetUp() override {
      if constexpr (!RHYDB_DEBUG_ASSERTIONS) {
         GTEST_SKIP() << "nodes check their column references in debug builds only";
      }
   }
};

}  // namespace

TEST_F(VerifyColumnReferences, acceptsAConsistentPlan) {
   EXPECT_NO_THROW({
      // project({id, copy})(map({copy := id})(filter(id is null)(scan[id])))
      auto filter = std::make_unique<operators::FilterNode>(
         makeScan(std::make_unique<scalar_expressions::BoolLiteral>(true), {PRIMARY_KEY}),
         std::make_unique<scalar_expressions::IsNull>(PRIMARY_KEY)
      );
      auto map = std::make_unique<operators::MapNode>(std::move(filter), copyOf(PRIMARY_KEY));
      const operators::ProjectNode project(
         std::move(map), {PRIMARY_KEY, {.name = "copy", .type = DataType::STRING}}
      );
   });
}

TEST_F(VerifyColumnReferences, rejectsBuildingANodeReadingAColumnItsInputLacks) {
   EXPECT_THAT(
      [&]() { const operators::ProjectNode project(makeInput({PRIMARY_KEY}), {COUNTRY}); },
      ThrowsMessage<std::runtime_error>(HasSubstr("Project references column country:"))
   );
}

TEST_F(VerifyColumnReferences, rejectsAColumnReferencedWithAnotherType) {
   const ColumnIdentifier id_as_int{.name = "id", .type = DataType::INT32};
   EXPECT_THROW(
      operators::FilterNode(
         makeInput({PRIMARY_KEY}), std::make_unique<scalar_expressions::IsNull>(id_as_int)
      ),
      std::runtime_error
   );
}

TEST_F(VerifyColumnReferences, checksAScanAgainstItsTable) {
   // A scan filter may read table columns that the scan does not output
   EXPECT_NO_THROW(makeScan(std::make_unique<scalar_expressions::IsNull>(PRIMARY_KEY), {}));

   EXPECT_THROW(
      makeScan(std::make_unique<scalar_expressions::IsNull>(COUNTRY), {}), std::runtime_error
   );
   EXPECT_THROW(
      makeScan(std::make_unique<scalar_expressions::BoolLiteral>(true), {COUNTRY}),
      std::runtime_error
   );
}

TEST_F(VerifyColumnReferences, checksJoinKeysAgainstTheirOwnSide) {
   EXPECT_NO_THROW(
      operators::JoinNode(
         makeInput({PRIMARY_KEY}),
         makeInput({COUNTRY}),
         {PRIMARY_KEY},
         {COUNTRY},
         arrow::acero::JoinType::INNER
      )
   );

   EXPECT_THROW(
      operators::JoinNode(
         makeInput({PRIMARY_KEY}),
         makeInput({COUNTRY}),
         {COUNTRY},
         {PRIMARY_KEY},
         arrow::acero::JoinType::INNER
      ),
      std::runtime_error
   );
}

TEST_F(VerifyColumnReferences, rejectsGivingANodeAChildLackingAColumnItReads) {
   operators::ProjectNode project(makeInput({PRIMARY_KEY, COUNTRY}), {COUNTRY});

   // Taking the child out leaves the node incomplete, which is not checked until it gets one back
   auto child = project.releaseChild();
   EXPECT_THAT(
      [&]() { project.setChild(makeInput({PRIMARY_KEY})); },
      ThrowsMessage<std::runtime_error>(HasSubstr("Project references column country:"))
   );
}

TEST_F(VerifyColumnReferences, rejectsGivingAJoinChildrenThatSwapItsKeys) {
   operators::JoinNode join(
      makeInput({PRIMARY_KEY}),
      makeInput({COUNTRY}),
      {PRIMARY_KEY},
      {COUNTRY},
      arrow::acero::JoinType::INNER
   );
   auto left = join.releaseLeft();
   auto right = join.releaseRight();

   EXPECT_THROW(join.setChildren(std::move(right), std::move(left)), std::runtime_error);
}

TEST_F(VerifyColumnReferences, rejectsEditsReadingAColumnTheInputLacks) {
   operators::ProjectNode project(makeInput({PRIMARY_KEY}), {PRIMARY_KEY});
   EXPECT_THROW(project.setFields({COUNTRY}), std::runtime_error);

   auto scan = makeScan(std::make_unique<scalar_expressions::BoolLiteral>(true), {PRIMARY_KEY});
   EXPECT_THROW(scan->setFields({COUNTRY}), std::runtime_error);
   EXPECT_THROW(
      scan->setFilter(std::make_unique<scalar_expressions::IsNull>(COUNTRY)), std::runtime_error
   );

   operators::MapNode map(makeInput({PRIMARY_KEY}), copyOf(PRIMARY_KEY));
   EXPECT_THROW(map.setAssignments(copyOf(COUNTRY)), std::runtime_error);
}
