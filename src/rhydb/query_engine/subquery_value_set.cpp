#include "rhydb/query_engine/subquery_value_set.h"

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include <arrow/acero/options.h>
#include <arrow/array.h>
#include <arrow/array/array_binary.h>
#include <arrow/array/array_primitive.h>

#include "rhydb/common/panic.h"
#include "rhydb/config/runtime_config.h"
#include "rhydb/query_engine/exec_node/arrow_batch_sink.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/query_plan.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"

namespace rhydb::query_engine {

namespace {

namespace se = scalar_expressions;
using ScalarExpressionPtr = std::unique_ptr<se::ScalarExpression>;

/// Turns the values of a subquery's single output column into typed scalar literals. Each supported
/// Arrow array type maps to the matching RhyDB literal, so `in(<subquery>)` stays type-agnostic.
/// Null values are skipped, or become null literals of `null_type` if it is given.
class LiteralCollectingVisitor : public arrow::ArrayVisitor {
   std::vector<ScalarExpressionPtr>& literals;
   std::optional<schema::DataTypePtr> null_type;

   template <typename LiteralType, typename ArrayType, typename GetValue>
   arrow::Status addAll(const ArrayType& array, const GetValue& get_value) {
      for (int64_t i = 0; i < array.length(); ++i) {
         if (!array.IsNull(i)) {
            literals.push_back(std::make_unique<LiteralType>(get_value(i)));
         } else if (null_type.has_value()) {
            literals.push_back(std::make_unique<se::NullLiteral>(*null_type));
         }
      }
      return arrow::Status::OK();
   }

  public:
   LiteralCollectingVisitor(
      std::vector<ScalarExpressionPtr>& literals,
      std::optional<schema::DataTypePtr> null_type
   )
       : literals(literals),
         null_type(std::move(null_type)) {}

   arrow::Status Visit(const arrow::LargeStringArray& array) override {
      return addAll<se::StringLiteral>(array, [&](int64_t row) {
         return std::string{array.GetView(row)};
      });
   }

   arrow::Status Visit(const arrow::Int32Array& array) override {
      return addAll<se::Int64Literal>(array, [&](int64_t row) { return array.Value(row); });
   }

   arrow::Status Visit(const arrow::Int64Array& array) override {
      return addAll<se::Int64Literal>(array, [&](int64_t row) { return array.Value(row); });
   }

   arrow::Status Visit(const arrow::DoubleArray& array) override {
      return addAll<se::FloatLiteral>(array, [&](int64_t row) { return array.Value(row); });
   }

   arrow::Status Visit(const arrow::FloatArray& array) override {
      return addAll<se::FloatLiteral>(array, [&](int64_t row) { return array.Value(row); });
   }

   arrow::Status Visit(const arrow::Date32Array& array) override {
      // common::Date32 is an int32 day count, which is exactly Date32Array's storage.
      return addAll<se::DateLiteral>(array, [&](int64_t row) { return array.Value(row); });
   }

   arrow::Status Visit(const arrow::TimestampArray& array) override {
      for (int64_t i = 0; i < array.length(); ++i) {
         if (!array.IsNull(i)) {
            // Timestamps are always `timestamp[us, UTC]`, the storage of common::Timestamp
            add<se::TimestampLiteral>(array.Value(i));
         }
      }
      return arrow::Status::OK();
   }

   arrow::Status Visit(const arrow::BooleanArray& array) override {
      return addAll<se::BoolLiteral>(array, [&](int64_t row) { return array.Value(row); });
   }
};

/// Collects the single output column of every batch into `visitor`.
class LiteralCollectingSink : public exec_node::ArrowBatchSink {
   LiteralCollectingVisitor& visitor;

  public:
   explicit LiteralCollectingSink(LiteralCollectingVisitor& visitor)
       : visitor(visitor) {}

   arrow::Status writeBatch(const arrow::compute::ExecBatch& batch) override {
      if (batch.values.empty()) {
         return arrow::Status::OK();
      }
      const auto& datum = batch.values.front();
      std::shared_ptr<arrow::Array> array;
      if (datum.is_array()) {
         array = datum.make_array();
      } else {
         ARROW_ASSIGN_OR_RAISE(array, arrow::MakeArrayFromScalar(*datum.scalar(), batch.length));
      }
      return array->Accept(&visitor);
   }

   arrow::Status finish() override { return arrow::Status::OK(); }
};

bool isSupportedScalarType(const schema::DataTypePtr& type) {
   using Kind = schema::DataType::Kind;
   switch (type->getPlainType()->getKind()) {
      case Kind::STRING:
      case Kind::INT32:
      case Kind::INT64:
      case Kind::FLOAT:
      case Kind::DATE32:
      case Kind::TIMESTAMP:
      case Kind::BOOL:
         return true;
      default:
         return false;
   }
}

/// Plans and executes `subquery`, and collects its single output column (see
/// LiteralCollectingVisitor)
std::vector<ScalarExpressionPtr> runSubquery(
   operators::QueryNodePtr subquery,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
   std::string_view request_id,
   std::optional<schema::DataTypePtr> null_type
) {
   auto query_plan = Planner::planQuery(
      std::move(subquery), tables, config::RuntimeConfig::withDefaults().query_options, request_id
   );

   std::vector<ScalarExpressionPtr> literals;
   LiteralCollectingVisitor visitor{literals, std::move(null_type)};
   LiteralCollectingSink sink{visitor};
   constexpr uint64_t TIMEOUT_SECONDS = 120;
   query_plan.executeAndWrite(sink, TIMEOUT_SECONDS);
   return literals;
}

}  // namespace

std::vector<ScalarExpressionPtr> materializeSubqueryColumnLiterals(
   operators::QueryNodePtr subquery,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
   std::string_view request_id
) {
   const auto output_schema = subquery->getOutputSchema();
   CHECK_RHYDB_QUERY(
      output_schema.size() == 1,
      "in(<subquery>) requires the subquery to produce exactly one column, but it produces {}.",
      output_schema.size()
   );
   CHECK_RHYDB_QUERY(
      isSupportedScalarType(output_schema.front().type),
      "in(<subquery>): the subquery column has type {}, which is not a supported scalar type.",
      schema::dataTypeToString(output_schema.front().type)
   );
   return runSubquery(std::move(subquery), tables, request_id, std::nullopt);
}

ScalarExpressionPtr materializeSubqueryValue(
   operators::QueryNodePtr subquery,
   const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
   std::string_view request_id
) {
   const auto output_schema = subquery->getOutputSchema();
   RHYDB_ASSERT(output_schema.size() == 1);
   CHECK_RHYDB_QUERY(
      isSupportedScalarType(output_schema.front().type),
      "the subquery value has type {}, which is not a supported scalar type.",
      schema::dataTypeToString(output_schema.front().type)
   );
   auto literals = runSubquery(std::move(subquery), tables, request_id, output_schema.front().type);
   CHECK_RHYDB_QUERY(
      literals.size() == 1,
      "the subquery must produce exactly one value, but it produces {}.",
      literals.size()
   );
   return std::move(literals.front());
}

}  // namespace rhydb::query_engine
