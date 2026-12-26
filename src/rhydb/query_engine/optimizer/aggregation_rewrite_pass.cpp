#include "rhydb/query_engine/optimizer/aggregation_rewrite_pass.h"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "rhydb/query_engine/operators/aggregate_node.h"
#include "rhydb/query_engine/operators/bitmap_aggregation_node.h"
#include "rhydb/query_engine/operators/count_filter_node.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/operators/table_scan_node.h"
#include "rhydb/query_engine/scalar_expressions/at.h"
#include "rhydb/query_engine/scalar_expressions/cast.h"
#include "rhydb/query_engine/scalar_expressions/concat.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/iso_week.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/query_engine/scalar_expressions/zstd_decompress_scalar.h"
#include "rhydb/schema/database_schema.h"

namespace rhydb::query_engine::optimizer {

namespace {

bool isSequenceColumn(const schema::ColumnIdentifier& column) {
   return schema::isA<schema::SequenceType>(column.type);
}

bool isBareCount(const operators::AggregateNode& node) {
   return node.aggregates.size() == 1 &&
          node.aggregates[0].function == operators::AggregateFunction::COUNT &&
          !node.aggregates[0].source_column.has_value();
}

std::optional<std::reference_wrapper<const operators::MapNode::Assignment>> findAssignment(
   std::optional<std::reference_wrapper<const operators::MapNode>> map,
   const std::string& field
) {
   if (!map.has_value()) {
      return std::nullopt;
   }
   const auto& assignments = map->get().assignments;
   const auto assignment = std::ranges::find_if(assignments, [&](const auto& candidate) {
      return candidate.output_column.name == field;
   });
   if (assignment == assignments.end()) {
      return std::nullopt;
   }
   return *assignment;
}

struct SequencePositionKey {
   const schema::ColumnIdentifier& column;
   uint32_t position;  // 1-indexed character position
};

/// Matches `at(pos, col)` or `at(pos, zstdDecompress(col))`; decompression is irrelevant to the
/// bitmap engine.
std::optional<SequencePositionKey> asSequencePositionKey(
   const operators::MapNode::Assignment& assignment
) {
   const auto* at_expression =
      scalar_expressions::dynCast<scalar_expressions::At>(assignment.expression.get());
   if (at_expression == nullptr) {
      return std::nullopt;
   }
   const auto* decompress = scalar_expressions::dynCast<scalar_expressions::ZstdDecompressScalar>(
      at_expression->input.get()
   );
   const auto* field_ref = scalar_expressions::dynCast<scalar_expressions::FieldRef>(
      decompress != nullptr ? decompress->input.get() : at_expression->input.get()
   );
   if (field_ref == nullptr) {
      return std::nullopt;
   }
   return SequencePositionKey{.column = field_ref->column, .position = at_expression->position};
}

struct GroupBySource {
   std::optional<std::reference_wrapper<const operators::MapNode>> map;
   operators::TableScanNode& scan;
};

std::optional<GroupBySource> groupBySource(operators::QueryNode& aggregate_child) {
   const auto* map = dynamic_cast<const operators::MapNode*>(&aggregate_child);

   operators::QueryNode* scan_node = &aggregate_child;
   if (map != nullptr) {
      scan_node = map->child.get();
   }

   auto* scan = dynamic_cast<operators::TableScanNode*>(scan_node);
   if (scan == nullptr) {
      return std::nullopt;
   }
   std::optional<std::reference_wrapper<const operators::MapNode>> map_ref;
   if (map != nullptr) {
      map_ref = *map;
   }
   return GroupBySource{.map = map_ref, .scan = *scan};
}

/// `field := seq.at(pos)`
std::optional<operators::GroupingDimension> matchSequencePositionDimension(
   const GroupBySource& source,
   const schema::ColumnIdentifier& group_by_field
) {
   const auto assignment = findAssignment(source.map, group_by_field.name);
   if (!assignment.has_value()) {
      return std::nullopt;
   }
   const auto key = asSequencePositionKey(assignment->get());
   if (!key.has_value()) {
      return std::nullopt;
   }
   const auto column = source.scan.table->schema->getColumn(key->column.name);
   if (!column.has_value() || !isSequenceColumn(column.value())) {
      return std::nullopt;
   }
   return operators::SequencePositionDimension{
      column.value(),
      key->position - 1,
      column->type->getKind() == schema::DataType::Kind::NUCLEOTIDE_SEQUENCE,
      group_by_field.name,
   };
}

/// A dictionary-encoded scan column, or `x := dict_column`
std::optional<operators::GroupingDimension> matchIndexedColumnDimension(
   const GroupBySource& source,
   const schema::ColumnIdentifier& group_by_field
) {
   std::string column_name = group_by_field.name;
   if (const auto assignment = findAssignment(source.map, group_by_field.name)) {
      const auto* field_ref = scalar_expressions::dynCast<scalar_expressions::FieldRef>(
         assignment->get().expression.get()
      );
      if (field_ref == nullptr) {
         return std::nullopt;
      }
      column_name = field_ref->column.name;
   }
   const auto column = source.scan.table->schema->getColumn(column_name);
   if (!column.has_value() || !schema::isA<schema::DictionaryType>(column->type)) {
      return std::nullopt;
   }
   return operators::IndexedColumnDimension{column.value(), group_by_field.name};
}

bool isGroupableScalarType(const schema::DataTypePtr& type) {
   using Kind = schema::DataType::Kind;
   switch (type->getPlainType()->getKind()) {
      case Kind::STRING:
      case Kind::INT32:
      case Kind::INT64:
      case Kind::FLOAT:
      case Kind::BOOL:
      case Kind::DATE32:
         return true;
      case Kind::DICTIONARY_ENCODED:
      case Kind::AMINO_ACID_SEQUENCE:
      case Kind::NUCLEOTIDE_SEQUENCE:
      case Kind::ZSTD_COMPRESSED_STRING:
      case Kind::BINARY:
      // no value traits for timestamps (see buildDimensionIndex)
      case Kind::TIMESTAMP:
         return false;
   }
   return false;
}

// NOLINTNEXTLINE(misc-no-recursion)
bool isEvaluableGroupableExpression(
   const scalar_expressions::ScalarExpression& expression,
   const schema::TableSchema& table_schema
) {
   using scalar_expressions::At;
   using scalar_expressions::Cast;
   using scalar_expressions::Concat;
   using scalar_expressions::dynCast;
   using scalar_expressions::FieldRef;
   using scalar_expressions::IsoWeek;
   using scalar_expressions::ScalarExpression;
   switch (expression.kind()) {
      case ScalarExpression::Kind::FIELD_REF: {
         const auto* field_ref = dynCast<FieldRef>(&expression);
         const auto column = table_schema.getColumn(field_ref->column.name);
         return column.has_value() && isGroupableScalarType(column->type);
      }
      case ScalarExpression::Kind::INT32_LITERAL:
      case ScalarExpression::Kind::INT64_LITERAL:
      case ScalarExpression::Kind::FLOAT_LITERAL:
      case ScalarExpression::Kind::STRING_LITERAL:
      case ScalarExpression::Kind::BOOL_LITERAL:
      case ScalarExpression::Kind::DATE_LITERAL:
         return true;
      case ScalarExpression::Kind::AT:
         return isEvaluableGroupableExpression(*dynCast<At>(&expression)->input, table_schema);
      case ScalarExpression::Kind::ISO_WEEK:
         return isEvaluableGroupableExpression(*dynCast<IsoWeek>(&expression)->input, table_schema);
      case ScalarExpression::Kind::CAST:
         return isEvaluableGroupableExpression(*dynCast<Cast>(&expression)->input, table_schema);
      case ScalarExpression::Kind::CONCAT: {
         const auto* concat = dynCast<Concat>(&expression);
         return isEvaluableGroupableExpression(*concat->left, table_schema) &&
                isEvaluableGroupableExpression(*concat->right, table_schema);
      }
      default:
         return false;
   }
}

/// e.g. `week := date.isoWeek()`
std::optional<operators::GroupingDimension> matchScalarExpressionDimension(
   const GroupBySource& source,
   const schema::ColumnIdentifier& group_by_field
) {
   const auto assignment = findAssignment(source.map, group_by_field.name);
   if (!assignment.has_value()) {
      return std::nullopt;
   }
   const auto& expression = *assignment->get().expression;
   if (
      expression.freeIUs().empty() || !isGroupableScalarType(expression.type()) ||
      !isEvaluableGroupableExpression(expression, *source.scan.table->schema)
   ) {
      return std::nullopt;
   }
   return operators::ScalarExpressionDimension{
      expression.clone(),
      expression.type(),
      group_by_field.name,
   };
}

std::optional<operators::GroupingDimension> resolveDimension(
   const GroupBySource& source,
   const schema::ColumnIdentifier& group_by_field
) {
   if (auto dimension = matchSequencePositionDimension(source, group_by_field)) {
      return dimension;
   }
   if (auto dimension = matchIndexedColumnDimension(source, group_by_field)) {
      return dimension;
   }
   if (auto dimension = matchScalarExpressionDimension(source, group_by_field)) {
      return dimension;
   }
   return std::nullopt;
}

bool isBitmapBacked(const operators::GroupingDimension& dimension) {
   return !std::holds_alternative<operators::ScalarExpressionDimension>(dimension);
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr AggregationRewritePass::operator()(operators::AggregateNode& node) {
   propagateToNode(node.child);

   if (!isBareCount(node)) {
      return nullptr;
   }

   auto source = groupBySource(*node.child);
   if (!source.has_value()) {
      return nullptr;
   }

   // The map does not change the row count, so it can be dropped
   if (node.group_by_fields.empty()) {
      return std::make_unique<operators::CountFilterNode>(
         std::move(source->scan.table),
         std::move(source->scan.filter),
         node.aggregates[0].output_name
      );
   }

   std::vector<operators::GroupingDimension> dimensions;
   dimensions.reserve(node.group_by_fields.size());
   for (const auto& group_by_field : node.group_by_fields) {
      auto dimension = resolveDimension(*source, group_by_field);
      if (!dimension.has_value()) {
         return nullptr;
      }
      dimensions.push_back(std::move(dimension.value()));
   }

   if (std::ranges::none_of(dimensions, isBitmapBacked)) {
      return nullptr;
   }

   return std::make_unique<operators::BitmapAggregationNode>(
      std::move(source->scan.table),
      std::move(source->scan.filter),
      std::move(dimensions),
      node.aggregates[0].output_name
   );
}

}  // namespace rhydb::query_engine::optimizer
