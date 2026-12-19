#include "rhydb/query_engine/saneql/ast_to_query.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <variant>
#include <vector>

#include <arrow/builder.h>
#include <arrow/compute/api.h>
#include <arrow/table.h>
#include <fmt/format.h>
#include <fmt/ranges.h>
#include <re2/re2.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/exec_node/arrow_util.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/operators/aggregate_node.h"
#include "rhydb/query_engine/operators/fetch_node.h"
#include "rhydb/query_engine/operators/filter_node.h"
#include "rhydb/query_engine/operators/join_node.h"
#include "rhydb/query_engine/operators/map_node.h"
#include "rhydb/query_engine/operators/order_by_node.h"
#include "rhydb/query_engine/operators/project_node.h"
#include "rhydb/query_engine/operators/schema_node.h"
#include "rhydb/query_engine/operators/table_literal_node.h"
#include "rhydb/query_engine/operators/table_scan_node.h"
#include "rhydb/query_engine/operators/tables_node.h"
#include "rhydb/query_engine/operators/transitive_closure_node.h"
#include "rhydb/query_engine/operators/union_all_node.h"
#include "rhydb/query_engine/operators/unresolved_insertions_node.h"
#include "rhydb/query_engine/operators/unresolved_most_recent_common_ancestor_node.h"
#include "rhydb/query_engine/operators/unresolved_mutations_node.h"
#include "rhydb/query_engine/operators/unresolved_phylo_subtree_node.h"
#include "rhydb/query_engine/operators/with_ordinality_node.h"
#include "rhydb/query_engine/order_by_field.h"
#include "rhydb/query_engine/saneql/ast.h"
#include "rhydb/query_engine/saneql/function_definitions.h"
#include "rhydb/query_engine/saneql/function_registry.h"
#include "rhydb/query_engine/saneql/lineage_from_tables.h"
#include "rhydb/query_engine/saneql/standard_library.h"
#include "rhydb/query_engine/saneql/table_literal_builder.h"
#include "rhydb/query_engine/scalar_expressions/and.h"
#include "rhydb/query_engine/scalar_expressions/at.h"
#include "rhydb/query_engine/scalar_expressions/bitwise_xor.h"
#include "rhydb/query_engine/scalar_expressions/cast.h"
#include "rhydb/query_engine/scalar_expressions/coalesce.h"
#include "rhydb/query_engine/scalar_expressions/comparison.h"
#include "rhydb/query_engine/scalar_expressions/concat.h"
#include "rhydb/query_engine/scalar_expressions/date_between.h"
#include "rhydb/query_engine/scalar_expressions/exact.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/float_between.h"
#include "rhydb/query_engine/scalar_expressions/has_mutation.h"
#include "rhydb/query_engine/scalar_expressions/hash.h"
#include "rhydb/query_engine/scalar_expressions/insertion_contains.h"
#include "rhydb/query_engine/scalar_expressions/int_between.h"
#include "rhydb/query_engine/scalar_expressions/is.h"
#include "rhydb/query_engine/scalar_expressions/is_null.h"
#include "rhydb/query_engine/scalar_expressions/iso_week.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/query_engine/scalar_expressions/maybe.h"
#include "rhydb/query_engine/scalar_expressions/mutation_profile.h"
#include "rhydb/query_engine/scalar_expressions/negation.h"
#include "rhydb/query_engine/scalar_expressions/nof.h"
#include "rhydb/query_engine/scalar_expressions/or.h"
#include "rhydb/query_engine/scalar_expressions/phylo_child_filter.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/query_engine/scalar_expressions/string_search.h"
#include "rhydb/query_engine/scalar_expressions/symbol_equals.h"
#include "rhydb/query_engine/scalar_expressions/zstd_decompress_scalar.h"
#include "rhydb/query_engine/subquery_value_set.h"
#include "rhydb/storage/column/data_type_visitor.h"
#include "rhydb/storage/column/sequence_column.h"
#include "rhydb/storage/column/zstd_compressed_string_column.h"

using rhydb::AminoAcid;
using rhydb::Nucleotide;
using rhydb::query_engine::filter::operators::Comparator;
using rhydb::query_engine::saneql::ast::BinaryOp;
using rhydb::query_engine::saneql::ast::TypeCast;
using rhydb::query_engine::scalar_expressions::castConstant;
using rhydb::query_engine::scalar_expressions::Coalesce;
using rhydb::query_engine::scalar_expressions::isCastSupported;
using rhydb::query_engine::scalar_expressions::NullLiteral;
using rhydb::query_engine::scalar_expressions::ScalarExpression;
using rhydb::schema::DataType;
using rhydb::schema::DataTypePtr;
using rhydb::schema::dataTypeToString;
using rhydb::schema::fromSchemaTypeName;
using rhydb::storage::column::Column;
using rhydb::storage::column::SequenceColumn;
using rhydb::storage::column::ZstdCompressedStringColumn;

namespace rhydb::query_engine::saneql {

namespace {

/// Returns `convert()`, the conversion of `ast`. If `ast` was expanded from the body of a
/// definition, an error of the conversion names that definition and its call, as the body is not
/// in the query. Nested nodes of the same body name it only once, and a definition used in the body
/// of another is named before it.
template <typename Convert>
// NOLINTNEXTLINE(misc-no-recursion)
auto withDefinitionInErrors(const ast::Expression& ast, const Convert& convert) {
   if (ast.expanded_from.empty()) {
      return convert();
   }
   try {
      return convert();
   } catch (const IllegalQueryException& exception) {
      // The nodes of the body take the location of the call (see expandFunctionDefinitions)
      const auto context =
         fmt::format("in {}(...) at {}: ", ast.expanded_from, ast.location.toString());
      const std::string_view message = exception.what();
      if (message.starts_with(context)) {
         throw;
      }
      throw IllegalQueryException(fmt::format("{}{}", context, message));
   }
}

/// Resolves a column name against the input's output schema so that filter leaf
/// expressions can carry the column's actual {name, type}.
schema::ColumnIdentifier resolveColumn(
   const std::string& column_name,
   const std::vector<schema::ColumnIdentifier>& schema
) {
   const auto found =
      std::ranges::find_if(schema, [&](const auto& col) { return col.name == column_name; });
   CHECK_RHYDB_QUERY(
      found != schema.end(), "The database does not contain the column '{}'", column_name
   );
   return *found;
}

/// Builds a scalar Expression from a function call (e.g. `seq.at(3)`) appearing in
/// a scalar position. The handler resolves referenced columns against `schema`;
/// this additionally validates that every referenced column exists so a missing
/// column produces a diagnostic with the call's context and location.
std::unique_ptr<ScalarExpression> convertScalarFunctionCall(
   const ast::FunctionCall& call,
   const SourceLocation& location,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
) {
   const auto* entry = ScalarFunctionRegistry::instance().findFunction(call.function_name);
   CHECK_RHYDB_QUERY(
      entry != nullptr,
      "{} references unknown scalar function '{}' at {}:{}",
      error_context,
      call.function_name,
      location.line,
      location.column
   );
   auto bound = bindArguments(
      call.function_name, entry->signature, call.positional_arguments, call.named_arguments
   );
   auto expression = entry->handler(bound, schema, context);
   // Validate that every referenced column actually exists, mirroring the check for
   // a bare column reference.
   for (const auto& referenced : expression->freeIUs()) {
      const bool exists =
         std::ranges::any_of(schema, [&](const auto& col) { return col.name == referenced.name; });
      CHECK_RHYDB_QUERY(
         exists,
         "{} references unknown column '{}' at {}:{}",
         error_context,
         referenced.name,
         location.line,
         location.column
      );
   }
   return expression;
}

std::unique_ptr<ScalarExpression> convertTypeCast(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
);

/// Converts a saneql expression into a RhyDB scalar Expression: a value-producing
/// expression (as opposed to convertToFilter, which yields a boolean predicate).
/// Supported forms are literals (int, float, string, bool), references to an
/// existing column of `schema` (resolved to that column's type), scalar
/// function calls (see convertScalarFunctionCall) and type casts (see convertTypeCast).
/// `error_context` prefixes diagnostics so callers can describe where the expression appears
/// (e.g. "map() field 'x'").
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> convertToScalarWithoutDefinition(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
) {
   const auto& value = ast.value;
   const auto& location = ast.location;

   if (std::holds_alternative<ast::Identifier>(value)) {
      const auto& name = std::get<ast::Identifier>(value).name;
      auto found = std::ranges::find_if(schema, [&](const auto& col) { return col.name == name; });
      CHECK_RHYDB_QUERY(
         found != schema.end(),
         "{} references unknown column '{}' at {}:{}",
         error_context,
         name,
         location.line,
         location.column
      );
      return std::make_unique<scalar_expressions::FieldRef>(*found);
   }
   if (std::holds_alternative<ast::IntLiteral>(value)) {
      // Integer literals are width-agnostic: the value is kept as a full-range int64
      // and the int32 range check (and column routing) happens at compile time, once
      // the actual column type is known.
      return std::make_unique<scalar_expressions::Int64Literal>(
         std::get<ast::IntLiteral>(value).value
      );
   }
   if (std::holds_alternative<ast::FloatLiteral>(value)) {
      return std::make_unique<scalar_expressions::FloatLiteral>(
         std::get<ast::FloatLiteral>(value).value
      );
   }
   if (std::holds_alternative<ast::StringLiteral>(value)) {
      return std::make_unique<scalar_expressions::StringLiteral>(
         std::get<ast::StringLiteral>(value).value
      );
   }
   if (std::holds_alternative<ast::BoolLiteral>(value)) {
      return std::make_unique<scalar_expressions::BoolLiteral>(
         std::get<ast::BoolLiteral>(value).value
      );
   }
   if (std::holds_alternative<ast::FunctionCall>(value)) {
      return convertScalarFunctionCall(
         std::get<ast::FunctionCall>(value), location, schema, error_context, context
      );
   }
   if (std::holds_alternative<TypeCast>(value)) {
      return convertTypeCast(ast, schema, error_context, context);
   }

   throw IllegalQueryException(
      "{} must be a literal value (int, float, string, bool, or date), a column reference, or a "
      "scalar function call at {}:{}",
      error_context,
      location.line,
      location.column
   );
}

/// The type a cast `expr::<name>` converts to: any type of a schema definition that holds plain
/// values.
DataTypePtr resolveCastTargetType(const TypeCast& cast, const SourceLocation& location) {
   const auto kind = fromSchemaTypeName(cast.target_type);
   // Sequence kinds are parameterized and therefore have no type of their own here
   auto type = kind.has_value() ? schema::nonParameterizedDataType(*kind) : DataTypePtr{};
   const bool is_value_type = type != nullptr && type != DataType::ZSTD_COMPRESSED_STRING;
   CHECK_RHYDB_QUERY(
      is_value_type,
      "cannot cast to unknown type '{}' at {}:{}; supported types are string, date, timestamp, "
      "boolean, int32, int64, float, binary",
      cast.target_type,
      location.line,
      location.column
   );
   return type;
}

bool isLiteral(const ScalarExpression& expression) {
   using Kind = ScalarExpression::Kind;
   switch (expression.kind()) {
      case Kind::INT32_LITERAL:
      case Kind::INT64_LITERAL:
      case Kind::FLOAT_LITERAL:
      case Kind::STRING_LITERAL:
      case Kind::BOOL_LITERAL:
      case Kind::DATE_LITERAL:
      case Kind::TIMESTAMP_LITERAL:
      case Kind::BINARY_LITERAL:
      case Kind::NULL_LITERAL:
         return true;
      default:
         return false;
   }
}

/// The operand of a cast. A comparison or a logical expression, e.g. `(age > 3)::string`, produces
/// a boolean value, so it goes through the predicate converter.
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> convertCastOperand(
   const ast::Expression& operand,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
) {
   const bool is_boolean_expression = std::holds_alternative<ast::BinaryExpr>(operand.value) ||
                                      std::holds_alternative<ast::LogicalExpr>(operand.value) ||
                                      std::holds_alternative<ast::UnaryNotExpr>(operand.value);
   if (is_boolean_expression) {
      return convertToFilter(operand, schema, context);
   }
   return convertToScalar(operand, schema, error_context, context);
}

/// Converts `operand::<type>`. Casts of literals are evaluated right away and yield a literal of
/// the target type (so they can still be used wherever a literal is required, e.g. in
/// comparisons); casts of anything else are evaluated by Arrow when the query runs.
// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> convertTypeCast(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
) {
   const auto& cast = std::get<TypeCast>(ast.value);
   const auto& location = ast.location;
   const DataTypePtr target_type = resolveCastTargetType(cast, location);

   if (ast::isNullLiteral(*cast.operand)) {
      return std::make_unique<NullLiteral>(target_type);
   }
   if (
      target_type == DataType::DATE32 &&
      std::holds_alternative<ast::StringLiteral>(cast.operand->value)
   ) {
      return std::make_unique<scalar_expressions::DateLiteral>(extractDateValue(ast));
   }

   auto operand = convertCastOperand(*cast.operand, schema, error_context, context);
   const DataTypePtr source_type = operand->type()->getPlainType();
   CHECK_RHYDB_QUERY(
      isCastSupported(source_type, target_type),
      "{}: cannot cast from {} to {} at {}:{}",
      error_context,
      dataTypeToString(source_type),
      dataTypeToString(target_type),
      location.line,
      location.column
   );
   if (source_type == target_type) {
      return operand;
   }
   if (!isLiteral(*operand)) {
      return std::make_unique<scalar_expressions::Cast>(std::move(operand), target_type);
   }

   auto folded = castConstant(*operand, target_type);
   CHECK_RHYDB_QUERY(
      folded.ok(),
      "{}: cannot cast {} from {} to {} at {}:{}: {}",
      error_context,
      operand->toString(),
      dataTypeToString(source_type),
      dataTypeToString(target_type),
      location.line,
      location.column,
      folded.status().message()
   );
   return std::move(folded).ValueOrDie();
}

/// Maps a comparison ast::BinaryOp to the filter operator comparator.
Comparator toComparator(BinaryOp binary_op) {
   switch (binary_op) {
      case BinaryOp::EQUALS:
         return Comparator::EQUALS;
      case BinaryOp::NOT_EQUALS:
         return Comparator::NOT_EQUALS;
      case BinaryOp::LESS_THAN:
         return Comparator::LESS;
      case BinaryOp::LESS_EQUAL:
         return Comparator::LESS_OR_EQUALS;
      case BinaryOp::GREATER_THAN:
         return Comparator::HIGHER;
      case BinaryOp::GREATER_EQUAL:
         return Comparator::HIGHER_OR_EQUALS;
      default:
         throw IllegalQueryException("unexpected operator for comparison");
   }
}

ScalarExpressionPtr convertBinaryExprToFilter(
   const ast::BinaryExpr& bin_expr,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   switch (bin_expr.op) {
      case BinaryOp::EQUALS:
      case BinaryOp::NOT_EQUALS:
      case BinaryOp::LESS_THAN:
      case BinaryOp::LESS_EQUAL:
      case BinaryOp::GREATER_THAN:
      case BinaryOp::GREATER_EQUAL: {
         const Comparator comparator = toComparator(bin_expr.op);
         auto left =
            convertToScalar(*bin_expr.left, schema, "the left side of a comparison", context);
         auto right =
            convertToScalar(*bin_expr.right, schema, "the right side of a comparison", context);
         return std::make_unique<scalar_expressions::Comparison>(
            std::move(left), std::move(right), comparator
         );
      }
   }
   throw IllegalQueryException("unhandled binary operator");
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr convertLogicalExprToFilter(
   const ast::LogicalExpr& logical_expr,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   scalar_expressions::ScalarExpressionVector children;
   children.reserve(logical_expr.operands.size());
   for (const auto& operand : logical_expr.operands) {
      children.push_back(convertToFilter(*operand, schema, context));
   }
   switch (logical_expr.op) {
      case ast::LogicalOp::AND:
         return std::make_unique<scalar_expressions::And>(std::move(children));
      case ast::LogicalOp::OR:
         return std::make_unique<scalar_expressions::Or>(std::move(children));
   }
   RHYDB_UNREACHABLE();
}

// ========================================================================
// Scalar function handlers (registered in ScalarFunctionRegistry)
// ========================================================================

ScalarExpressionPtr handleBetween(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   auto column_name = extractIdentifierName(args.at("column"));
   const auto& from_expr = args.at("from");
   const auto& to_expr = args.at("to");

   const auto column = resolveColumn(column_name, schema);
   // TODO(#1868): support timestamp columns in between() by rewriting to >= and <=
   // The between expressions below compare with dates and numbers directly, which Arrow would
   // silently accept for a timestamp column
   CHECK_RHYDB_QUERY(
      column.type->getPlainType() != DataType::TIMESTAMP,
      "between() does not support the timestamp column '{}'; use '{} >= from && {} <= to'",
      column.name,
      column.name,
      column.name
   );

   if (isDateExpression(from_expr) || isDateExpression(to_expr)) {
      return std::make_unique<scalar_expressions::DateBetween>(
         column, extractOptionalDateValue(from_expr), extractOptionalDateValue(to_expr)
      );
   }
   if (isFloatLiteral(from_expr) || isFloatLiteral(to_expr)) {
      std::optional<double> from_val;
      std::optional<double> to_val;
      if (!isNullLiteral(from_expr)) {
         from_val = extractNumericAsFloatLiteral(from_expr);
      }
      if (!isNullLiteral(to_expr)) {
         to_val = extractNumericAsFloatLiteral(to_expr);
      }
      return std::make_unique<scalar_expressions::FloatBetween>(column, from_val, to_val);
   }
   if (isIntLiteral(from_expr) || isIntLiteral(to_expr)) {
      std::optional<int64_t> from_val;
      std::optional<int64_t> to_val;
      if (!isNullLiteral(from_expr)) {
         from_val = extractInt64Literal(from_expr);
      }
      if (!isNullLiteral(to_expr)) {
         to_val = extractInt64Literal(to_expr);
      }
      return std::make_unique<scalar_expressions::IntBetween>(column, from_val, to_val);
   }
   throw IllegalQueryException(
      "Could not infer type of between expression. From-value or to-value needs to be a typed "
      "non-null value, got from: '{}' to: '{}'",
      from_expr.toString(),
      to_expr.toString()
   );
}

/// `column = v1 || column = v2 || ...`, or `false` for no values. A bitmap union on indexed
/// columns.
ScalarExpressionPtr buildValueSetPredicate(
   const schema::ColumnIdentifier& column,
   std::vector<ScalarExpressionPtr> value_literals
) {
   if (value_literals.empty()) {
      return std::make_unique<scalar_expressions::BoolLiteral>(false);
   }
   scalar_expressions::ScalarExpressionVector comparisons;
   comparisons.reserve(value_literals.size());
   for (auto& literal : value_literals) {
      comparisons.push_back(
         std::make_unique<scalar_expressions::Comparison>(
            std::make_unique<scalar_expressions::FieldRef>(column),
            std::move(literal),
            Comparator::EQUALS
         )
      );
   }
   if (comparisons.size() == 1) {
      return std::move(comparisons.front());
   }
   return std::make_unique<scalar_expressions::Or>(std::move(comparisons));
}

ScalarExpressionPtr handleIn(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const schema::ColumnIdentifier column =
      resolveColumn(extractIdentifierName(args.at("column")), schema);
   const auto& values_expr = args.at("values");

   // Collect the candidate values as typed scalar literals, from either a set literal or a
   // subquery. `in` is agnostic both to the value source and to the column type.
   std::vector<ScalarExpressionPtr> value_literals;
   if (std::holds_alternative<ast::SetLiteral>(values_expr.value)) {
      for (const auto& elem : std::get<ast::SetLiteral>(values_expr.value).elements) {
         value_literals.push_back(convertToScalar(*elem, schema, "in() value", context));
      }
   } else {
      // A subquery (a table reference or pipeline) runs through the generic query-tree conversion
      // and is executed; its single column becomes the set.
      CHECK_RHYDB_QUERY(
         std::holds_alternative<ast::Identifier>(values_expr.value) ||
            std::holds_alternative<ast::FunctionCall>(values_expr.value),
         "in() expects a set literal (e.g. {{'a', 'b'}}) or a subquery (e.g. "
         "data.filter(...).project({{column}})), got {} at {}",
         values_expr.toString(),
         values_expr.location.toString()
      );
      auto subquery = convertExpression(values_expr, context);
      value_literals = materializeSubqueryColumnLiterals(
         std::move(subquery), context.catalog.tables(), "in_subquery"
      );
   }
   return buildValueSetPredicate(column, std::move(value_literals));
}

ScalarExpressionPtr handleIs(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& left_ast = args.at("left");
   const auto& right_ast = args.at("right");
   const bool left_is_null = isNullLiteral(left_ast);
   const bool right_is_null = isNullLiteral(right_ast);
   if (left_is_null && right_is_null) {
      return std::make_unique<scalar_expressions::BoolLiteral>(true);
   }
   // Unlike in a comparison, a bare `null` is allowed. It takes the type of the other side.
   ScalarExpressionPtr left =
      left_is_null ? nullptr : convertToScalar(left_ast, schema, "is() left argument", context);
   ScalarExpressionPtr right =
      right_is_null ? nullptr : convertToScalar(right_ast, schema, "is() right argument", context);
   if (left_is_null) {
      left = std::make_unique<NullLiteral>(right->type()->getPlainType());
   }
   if (right_is_null) {
      right = std::make_unique<NullLiteral>(left->type()->getPlainType());
   }
   return std::make_unique<scalar_expressions::Is>(std::move(left), std::move(right));
}

ScalarExpressionPtr handleIsNull(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   return std::make_unique<scalar_expressions::IsNull>(
      resolveColumn(extractIdentifierName(args.at("column")), schema)
   );
}

ScalarExpressionPtr handleIsNotNull(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   return std::make_unique<scalar_expressions::Negation>(
      std::make_unique<scalar_expressions::IsNull>(
         resolveColumn(extractIdentifierName(args.at("column")), schema)
      )
   );
}

ScalarExpressionPtr handlePhyloDescendantOf(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   return std::make_unique<scalar_expressions::PhyloChildFilter>(
      resolveColumn(extractIdentifierName(args.at("column")), schema),
      extractStringLiteral(args.at("node"))
   );
}

ScalarExpressionPtr handleLike(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   auto column_name = extractIdentifierName(args.at("column"));
   auto pattern = extractStringLiteral(args.at("pattern"));
   auto regex = std::make_unique<re2::RE2>(pattern);
   CHECK_RHYDB_QUERY(
      regex->ok(),
      "Invalid Regular Expression. The parsing of the regular expression failed with the "
      "error '{}'. See https://github.com/google/re2/wiki/Syntax for a Syntax specification.",
      regex->error()
   );
   return std::make_unique<scalar_expressions::StringSearch>(
      resolveColumn(column_name, schema), std::move(regex)
   );
}

template <typename SymbolType>
ScalarExpressionPtr handleSymbolEquals(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   const uint32_t position = extractUint32Literal(args.at("position"));
   CHECK_RHYDB_QUERY(position > 0, "The field 'position' is 1-indexed. Value of 0 not allowed.");
   const uint32_t position_idx = position - 1;
   auto symbol_str = extractStringLiteral(args.at("symbol"));
   CHECK_RHYDB_QUERY(
      symbol_str.size() == 1, "{}() symbol must be a single character", args.functionName()
   );
   auto sequence_name = extractStringLiteral(args.at("sequenceName"));
   auto column = resolveColumn(sequence_name, schema);
   char symbol_char = symbol_str[0];
   if (symbol_char == '.') {
      return std::make_unique<scalar_expressions::SymbolEquals<SymbolType>>(
         column, position_idx, scalar_expressions::SymbolOrDot<SymbolType>::dot()
      );
   }
   auto symbol = SymbolType::charToSymbol(symbol_char);
   CHECK_RHYDB_QUERY(
      symbol.has_value(), "{}() invalid symbol '{}'", args.functionName(), symbol_char
   );
   return std::make_unique<scalar_expressions::SymbolEquals<SymbolType>>(
      column, position_idx, scalar_expressions::SymbolOrDot<SymbolType>(symbol.value())
   );
}

template <typename SymbolType>
ScalarExpressionPtr handleHasMutation(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   const uint32_t position = extractUint32Literal(args.at("position"));
   CHECK_RHYDB_QUERY(position > 0, "The field 'position' is 1-indexed. Value of 0 not allowed.");
   auto sequence_name = extractStringLiteral(args.at("sequenceName"));
   auto column = resolveColumn(sequence_name, schema);
   return std::make_unique<scalar_expressions::HasMutation<SymbolType>>(
      std::move(column), position - 1
   );
}

template <typename SymbolType>
ScalarExpressionPtr handleInsertionContains(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   auto position = extractUint32Literal(args.at("position"));
   auto value = extractStringLiteral(args.at("value"));
   CHECK_RHYDB_QUERY(
      !value.empty(),
      "The field 'value' in an InsertionContains expression must not be an empty string"
   );
   auto sequence_name = extractStringLiteral(args.at("sequenceName"));
   auto column = resolveColumn(sequence_name, schema);
   return std::make_unique<scalar_expressions::InsertionContains<SymbolType>>(
      std::move(column), position, std::move(value)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleAt(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& input_ast = args.at("input");
   auto input = convertToScalar(input_ast, schema, "at() input", context);
   CHECK_RHYDB_QUERY(
      input->type()->getPlainType() == DataType::STRING,
      "at(): the input {} must be a string, but is of type {}",
      input_ast.toString(),
      dataTypeToString(input->type())
   );
   const uint32_t position = extractUint32Literal(args.at("position"));
   CHECK_RHYDB_QUERY(
      position > 0, "at(): the field 'position' is 1-indexed. Value of 0 not allowed."
   );
   return std::make_unique<scalar_expressions::At>(std::move(input), position);
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleIsoWeek(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& input_ast = args.at("input");
   auto input = convertToScalar(input_ast, schema, "isoWeek() input", context);
   CHECK_RHYDB_QUERY(
      input->type()->getPlainType() == DataType::DATE32,
      "isoWeek(): the input {} must be a date, but is of type {}",
      input_ast.toString(),
      dataTypeToString(input->type())
   );
   return std::make_unique<scalar_expressions::IsoWeek>(std::move(input));
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleHash(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& input_ast = args.at("input");
   auto input = convertToScalar(input_ast, schema, "hash() input", context);
   const auto input_type = input->type()->getPlainType();
   CHECK_RHYDB_QUERY(
      input_type == DataType::INT32 || input_type == DataType::INT64,
      "hash(): the input {} must be an integer, but is of type {}",
      input_ast.toString(),
      dataTypeToString(input->type())
   );
   return std::make_unique<scalar_expressions::Hash>(std::move(input));
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleBitwiseXor(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto convert_integer = [&](std::string_view side) {
      const auto& argument_ast = args.at(std::string{side});
      auto argument = convertToScalar(
         argument_ast, schema, fmt::format("bitwiseXor() {} argument", side), context
      );
      const auto type = argument->type()->getPlainType();
      CHECK_RHYDB_QUERY(
         type == DataType::INT32 || type == DataType::INT64,
         "bitwiseXor(): the {} argument {} must be an integer, but is of type {}",
         side,
         argument_ast.toString(),
         dataTypeToString(argument->type())
      );
      return argument;
   };
   auto left = convert_integer("left");
   auto right = convert_integer("right");
   // BitwiseXor needs two operands of the same type: widen an int32 operand next to an int64 one
   const auto widen_to_int64 = [](ScalarExpressionPtr& operand) {
      operand = std::make_unique<scalar_expressions::Cast>(std::move(operand), DataType::INT64);
   };
   const auto left_type = left->type()->getPlainType();
   const auto right_type = right->type()->getPlainType();
   if (left_type != right_type) {
      widen_to_int64(left_type == DataType::INT32 ? left : right);
   }
   return std::make_unique<scalar_expressions::BitwiseXor>(std::move(left), std::move(right));
}

ScalarExpressionPtr handleCurrentTime(
   const BoundArguments& /*args*/,
   const std::vector<schema::ColumnIdentifier>& /*schema*/,
   const QueryContext& context
) {
   return std::make_unique<scalar_expressions::TimestampLiteral>(context.start_time);
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleConcat(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& left_ast = args.at("left");
   auto left = convertToScalar(left_ast, schema, "concat() left argument", context);
   CHECK_RHYDB_QUERY(
      left->type()->getPlainType() == DataType::STRING,
      "concat(): the left argument {} must be a string, but is of type {}",
      left_ast.toString(),
      dataTypeToString(left->type())
   );
   const auto& right_ast = args.at("right");
   auto right = convertToScalar(right_ast, schema, "concat() right argument", context);
   CHECK_RHYDB_QUERY(
      right->type()->getPlainType() == DataType::STRING,
      "concat(): the right argument {} must be a string, but is of type {}",
      right_ast.toString(),
      dataTypeToString(right->type())
   );
   return std::make_unique<scalar_expressions::Concat>(std::move(left), std::move(right));
}

/// Integer literals are width-agnostic (int64). When the other side of a coalesce is an int32 or a
/// float, the literal takes that type, so e.g. `age.coalesce(0)` stays an int32.
ScalarExpressionPtr adaptIntegerLiteral(ScalarExpressionPtr literal, const DataTypePtr& target) {
   const bool is_target_numeric = target == DataType::INT32 || target == DataType::FLOAT;
   if (
      !scalar_expressions::isA<scalar_expressions::Int64Literal>(literal.get()) ||
      !is_target_numeric
   ) {
      return literal;
   }
   auto adapted = castConstant(*literal, target);
   CHECK_RHYDB_QUERY(
      adapted.ok(),
      "coalesce(): cannot cast {} from {} to {}: {}",
      literal->toString(),
      dataTypeToString(literal->type()),
      dataTypeToString(target),
      adapted.status().message()
   );
   return std::move(adapted).ValueOrDie();
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleCoalesce(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto& left_ast = args.at("left");
   const auto& right_ast = args.at("right");
   const bool left_is_null = isNullLiteral(left_ast);
   const bool right_is_null = isNullLiteral(right_ast);
   CHECK_RHYDB_QUERY(
      !(left_is_null && right_is_null),
      "coalesce(): at least one argument must have a type, e.g. null::int32"
   );

   // Unlike in a comparison, a bare `null` is allowed. It takes the type of the other side.
   ScalarExpressionPtr left =
      left_is_null ? nullptr
                   : convertToScalar(left_ast, schema, "coalesce() left argument", context);
   ScalarExpressionPtr right =
      right_is_null ? nullptr
                    : convertToScalar(right_ast, schema, "coalesce() right argument", context);
   if (left_is_null) {
      left = std::make_unique<NullLiteral>(right->type()->getPlainType());
   }
   if (right_is_null) {
      right = std::make_unique<NullLiteral>(left->type()->getPlainType());
   }

   const auto left_type = left->type()->getPlainType();
   const auto right_type = right->type()->getPlainType();
   left = adaptIntegerLiteral(std::move(left), right_type);
   right = adaptIntegerLiteral(std::move(right), left_type);
   CHECK_RHYDB_QUERY(
      left->type()->getPlainType() == right->type()->getPlainType(),
      "coalesce(): the arguments must have the same type, but {} is of type {} and {} is of type "
      "{}",
      left_ast.toString(),
      dataTypeToString(left_type),
      right_ast.toString(),
      dataTypeToString(right_type)
   );
   return std::make_unique<Coalesce>(std::move(left), std::move(right));
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleExact(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   return std::make_unique<scalar_expressions::Exact>(
      convertToFilter(args.at("child"), schema, context)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleMaybe(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   return std::make_unique<scalar_expressions::Maybe>(
      convertToFilter(args.at("child"), schema, context)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr handleNOf(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const int32_t number_of_matchers = extractInt32Literal(args.at("count"));
   bool match_exactly = false;
   if (const auto* expr = args.get("matchExactly")) {
      match_exactly = extractBoolLiteral(*expr);
   }
   const auto& children_set = extractSetLiteral(args.at("children"));
   scalar_expressions::ScalarExpressionVector children;
   for (const auto& child_expr : children_set.elements) {
      children.push_back(convertToFilter(*child_expr, schema, context));
   }
   return std::make_unique<scalar_expressions::NOf>(
      std::move(children), number_of_matchers, match_exactly
   );
}

template <typename SymbolType>
scalar_expressions::MutationProfile<SymbolType>::Mutation parseMutationRecord(
   const ast::RecordLiteral& record
) {
   uint32_t position_idx = 0;
   bool found_position = false;
   std::string symbol_str;
   bool found_symbol = false;

   for (const auto& field : record.fields) {
      if (field.name == "position") {
         const uint32_t pos_val = extractUint32Literal(*field.value);
         CHECK_RHYDB_QUERY(
            pos_val > 0,
            "The 'position' field in a {} MutationProfile mutation is 1-indexed; "
            "value 0 is not allowed",
            SymbolType::SYMBOL_NAME
         );
         position_idx = pos_val - 1;
         found_position = true;
      } else if (field.name == "symbol") {
         symbol_str = extractStringLiteral(*field.value);
         found_symbol = true;
      }
   }

   CHECK_RHYDB_QUERY(
      found_position,
      "Each mutation in a {} MutationProfile expression must have a 'position' field",
      SymbolType::SYMBOL_NAME
   );
   CHECK_RHYDB_QUERY(
      found_symbol,
      "Each mutation in a {} MutationProfile expression must have a 'symbol' field",
      SymbolType::SYMBOL_NAME
   );
   CHECK_RHYDB_QUERY(
      symbol_str.size() == 1,
      "The 'symbol' field in a {} MutationProfile mutation must be a single character",
      SymbolType::SYMBOL_NAME
   );
   const auto sym = SymbolType::charToSymbol(symbol_str[0]);
   CHECK_RHYDB_QUERY(
      sym.has_value(),
      "Invalid {} symbol '{}' in MutationProfile",
      SymbolType::SYMBOL_NAME,
      symbol_str[0]
   );

   return {position_idx, sym.value()};
}

template <typename SymbolType>
std::vector<typename scalar_expressions::MutationProfile<SymbolType>::Mutation> parseMutationList(
   const ast::SetLiteral& mutations_set
) {
   using MP = scalar_expressions::MutationProfile<SymbolType>;
   std::vector<typename MP::Mutation> parsed_mutations;
   for (const auto& elem : mutations_set.elements) {
      CHECK_RHYDB_QUERY(
         std::holds_alternative<ast::RecordLiteral>(elem->value),
         "Each element of 'mutations' in a {} MutationProfile expression must be a record "
         "literal with 'position' and 'symbol' fields",
         SymbolType::SYMBOL_NAME
      );
      parsed_mutations.push_back(
         parseMutationRecord<SymbolType>(std::get<ast::RecordLiteral>(elem->value))
      );
   }
   return parsed_mutations;
}

template <typename SymbolType>
ScalarExpressionPtr handleMutationProfile(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& /*context*/
) {
   const uint32_t distance = extractUint32Literal(args.at("distance"));
   auto sequence_name = extractStringLiteral(args.at("sequenceName"));
   auto column = resolveColumn(sequence_name, schema);

   const auto* query_seq_expr = args.get("querySequence");
   const auto* sequence_id_expr = args.get("sequenceId");
   const auto* mutations_expr = args.get("mutations");
   const int input_count = static_cast<int>(query_seq_expr != nullptr) +
                           static_cast<int>(sequence_id_expr != nullptr) +
                           static_cast<int>(mutations_expr != nullptr);
   CHECK_RHYDB_QUERY(
      input_count == 1,
      "Exactly one of 'querySequence', 'sequenceId', or 'mutations' must be provided in a {} "
      "MutationProfile expression, but {} were provided",
      SymbolType::SYMBOL_NAME,
      input_count
   );

   using MP = scalar_expressions::MutationProfile<SymbolType>;

   if (query_seq_expr != nullptr) {
      return std::make_unique<MP>(
         column, distance, typename MP::QuerySequenceInput{extractStringLiteral(*query_seq_expr)}
      );
   }
   if (sequence_id_expr != nullptr) {
      return std::make_unique<MP>(
         column, distance, typename MP::SequenceIdInput{extractStringLiteral(*sequence_id_expr)}
      );
   }

   CHECK_RHYDB_QUERY(
      std::holds_alternative<ast::SetLiteral>(mutations_expr->value),
      "The 'mutations' argument of a {} MutationProfile expression must be a set literal",
      SymbolType::SYMBOL_NAME
   );
   auto parsed_mutations =
      parseMutationList<SymbolType>(std::get<ast::SetLiteral>(mutations_expr->value));
   return std::make_unique<MP>(
      std::move(column), distance, typename MP::MutationsInput{std::move(parsed_mutations)}
   );
}

ScalarExpressionPtr convertIdentifierToFilter(
   const ast::Identifier& node,
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema
) {
   auto found =
      std::ranges::find_if(schema, [&](const auto& col) { return col.name == node.name; });
   CHECK_RHYDB_QUERY(
      found != schema.end(),
      "filter references unknown column '{}' at {}:{}",
      node.name,
      ast.location.line,
      ast.location.column
   );
   return std::make_unique<scalar_expressions::FieldRef>(*found);
}

/// A cast used directly as a predicate, e.g. `filter(flag::boolean)`; only casts to boolean are
/// predicates.
ScalarExpressionPtr convertTypeCastToFilter(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   auto expression = convertToScalar(ast, schema, "filter", context);
   CHECK_RHYDB_QUERY(
      expression->type() == DataType::BOOL,
      "a cast to {} cannot be used as a filter predicate at {}:{}; only casts to boolean can",
      std::get<TypeCast>(ast.value).target_type,
      ast.location.line,
      ast.location.column
   );
   return expression;
}

ScalarExpressionPtr convertFunctionCallToFilter(
   const ast::FunctionCall& node,
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   const auto* entry = ScalarFunctionRegistry::instance().findFunction(node.function_name);
   CHECK_RHYDB_QUERY(entry != nullptr, "unknown scalar function '{}'", node.function_name);
   auto bound = bindArguments(
      node.function_name, entry->signature, node.positional_arguments, node.named_arguments
   );
   auto expression = entry->handler(bound, schema, context);
   // The registry also holds value-producing scalar functions (e.g. `at`), which are not filter
   // predicates. Reject them here rather than letting a non-boolean expression reach compile().
   CHECK_RHYDB_QUERY(
      expression->type() == DataType::BOOL,
      "scalar function '{}' produces a {} value and cannot be used as a filter predicate at {}:{}",
      node.function_name,
      dataTypeToString(expression->type()),
      ast.location.line,
      ast.location.column
   );
   return expression;
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> convertToScalar(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   std::string_view error_context,
   const QueryContext& context
) {
   // NOLINTNEXTLINE(misc-no-recursion)
   return withDefinitionInErrors(ast, [&] {
      return convertToScalarWithoutDefinition(ast, schema, error_context, context);
   });
}

namespace {

// NOLINTNEXTLINE(misc-no-recursion)
ScalarExpressionPtr convertToFilterWithoutDefinition(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   return std::visit(
      [&](const auto& node) -> ScalarExpressionPtr {
         using T = std::decay_t<decltype(node)>;

         if constexpr (std::is_same_v<T, ast::BinaryExpr>) {
            return convertBinaryExprToFilter(node, schema, context);
         } else if constexpr (std::is_same_v<T, ast::LogicalExpr>) {
            return convertLogicalExprToFilter(node, schema, context);
         } else if constexpr (std::is_same_v<T, ast::UnaryNotExpr>) {
            return std::make_unique<scalar_expressions::Negation>(
               convertToFilter(*node.operand, schema, context)
            );
         } else if constexpr (std::is_same_v<T, ast::BoolLiteral>) {
            return std::make_unique<scalar_expressions::BoolLiteral>(node.value);
         } else if constexpr (std::is_same_v<T, ast::Identifier>) {
            return convertIdentifierToFilter(node, ast, schema);
         } else if constexpr (std::is_same_v<T, ast::FunctionCall>) {
            return convertFunctionCallToFilter(node, ast, schema, context);
         } else if constexpr (std::is_same_v<T, TypeCast>) {
            return convertTypeCastToFilter(ast, schema, context);
         } else {
            throw IllegalQueryException(
               "unsupported expression type in filter context at {}:{}",
               ast.location.line,
               ast.location.column
            );
         }
      },
      ast.value
   );
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
std::unique_ptr<ScalarExpression> convertToFilter(
   const ast::Expression& ast,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   // NOLINTNEXTLINE(misc-no-recursion)
   return withDefinitionInErrors(ast, [&] {
      return convertToFilterWithoutDefinition(ast, schema, context);
   });
}

// ========================================================================
// Pipeline function handlers (registered in FunctionRegistry)
// ========================================================================

namespace {

operators::AggregateFunction parseAggregateFunctionName(const std::string& function_name) {
   if (function_name == "count") {
      return operators::AggregateFunction::COUNT;
   }
   if (function_name == "sum") {
      return operators::AggregateFunction::SUM;
   }
   if (function_name == "min") {
      return operators::AggregateFunction::MIN;
   }
   if (function_name == "max") {
      return operators::AggregateFunction::MAX;
   }
   throw IllegalQueryException(
      "unknown aggregate function '{}'. Valid functions: count, sum, min, max", function_name
   );
}

/// Checks the arguments of `count()` / `count(column)`: at most one source column, of any type
void validateCountArguments(const ast::RecordField& field, const ast::FunctionCall& func) {
   CHECK_RHYDB_QUERY(
      func.positional_arguments.size() <= 1 && func.named_arguments.empty(),
      "aggregate '{}': count expects no argument or exactly one column argument, e.g. count() or "
      "count(age)",
      field.name
   );
}

bool isNumericColumnType(const DataTypePtr& type) {
   const DataTypePtr plain_type = type->getPlainType();
   return plain_type == DataType::INT32 || plain_type == DataType::INT64 ||
          plain_type == DataType::FLOAT;
}

/// Checks the arguments of `sum(column)`: exactly one source column, which must be numeric
void validateSumArguments(
   const ast::RecordField& field,
   const ast::FunctionCall& func,
   const std::optional<schema::ColumnIdentifier>& source_column
) {
   CHECK_RHYDB_QUERY(
      func.positional_arguments.size() == 1 && func.named_arguments.empty(),
      "aggregate '{}': sum expects exactly one column argument, e.g. sum(age)",
      field.name
   );
   CHECK_RHYDB_QUERY(
      isNumericColumnType(source_column->type),
      "aggregate '{}': sum requires a numeric (int, int64 or float) column, but '{}' has type {}",
      field.name,
      source_column->name,
      dataTypeToString(source_column->type)
   );
}

bool isOrderedColumnType(const DataTypePtr& type) {
   const DataTypePtr plain_type = type->getPlainType();
   return isNumericColumnType(plain_type) || plain_type == DataType::DATE32 ||
          plain_type == DataType::TIMESTAMP || plain_type == DataType::STRING ||
          plain_type == DataType::BOOL;
}

/// Checks the arguments of `min(column)` / `max(column)`: exactly one source column, whose
/// values must be ordered (i.e. not a sequence)
void validateMinMaxArguments(
   const ast::RecordField& field,
   const ast::FunctionCall& func,
   const std::optional<schema::ColumnIdentifier>& source_column
) {
   CHECK_RHYDB_QUERY(
      func.positional_arguments.size() == 1 && func.named_arguments.empty(),
      "aggregate '{}': {} expects exactly one column argument, e.g. {}(age)",
      field.name,
      func.function_name,
      func.function_name
   );
   CHECK_RHYDB_QUERY(
      isOrderedColumnType(source_column->type),
      "aggregate '{}': {} requires a numeric, date, timestamp, string or boolean column, but '{}' "
      "has type {}",
      field.name,
      func.function_name,
      source_column->name,
      dataTypeToString(source_column->type)
   );
}

struct GroupByArgs {
   std::vector<operators::MapNode::Assignment> group_by_fields;
   std::vector<operators::AggregateDefinition> aggregates;
};

operators::AggregateDefinition parseAggregateDefinition(
   const ast::RecordField& field,
   const std::vector<schema::ColumnIdentifier>& schema
) {
   CHECK_RHYDB_QUERY(
      std::holds_alternative<ast::FunctionCall>(field.value->value),
      "aggregate definition '{}' must be a function call (e.g. count(), sum(col))",
      field.name
   );
   const auto& func = std::get<ast::FunctionCall>(field.value->value);
   auto agg_func = parseAggregateFunctionName(func.function_name);
   std::optional<schema::ColumnIdentifier> source_column;
   if (!func.positional_arguments.empty()) {
      auto source_column_name = extractIdentifierName(*func.positional_arguments[0].value);
      auto found = std::ranges::find_if(schema, [&](const auto& col) {
         return col.name == source_column_name;
      });
      CHECK_RHYDB_QUERY(
         found != schema.end(),
         "source column {} is not present in the input's output schema",
         source_column_name
      );
      source_column = *found;
   }
   if (agg_func == operators::AggregateFunction::COUNT) {
      validateCountArguments(field, func);
   }
   if (agg_func == operators::AggregateFunction::SUM) {
      validateSumArguments(field, func, source_column);
   }
   if (
      agg_func == operators::AggregateFunction::MIN || agg_func == operators::AggregateFunction::MAX
   ) {
      validateMinMaxArguments(field, func, source_column);
   }
   return {
      .output_name = field.name,
      .function = agg_func,
      .source_column = std::move(source_column),
   };
}

/// The output column name of a group key: its source text, with the `a[i]` sugar kept instead of
/// the desugared `at(a, i)`, so `S[10]` yields the column `S[10]` and a plain column keeps its
/// name.
// NOLINTNEXTLINE(misc-no-recursion)
std::string groupByColumnName(const ast::Expression& expression) {
   if (std::holds_alternative<ast::FunctionCall>(expression.value)) {
      const auto& call = std::get<ast::FunctionCall>(expression.value);
      if (
         call.function_name == "at" && call.positional_arguments.size() == 2 &&
         call.named_arguments.empty()
      ) {
         return fmt::format(
            "{}[{}]",
            groupByColumnName(*call.positional_arguments[0].value),
            call.positional_arguments[1].value->toString()
         );
      }
   }
   return expression.toString();
}

/// Parses the `by` set: each element is a scalar expression (a plain column being the simplest),
/// assigned to a column named after its source text (see groupByColumnName).
std::vector<operators::MapNode::Assignment> parseGroupByFields(
   const ast::SetLiteral& set,
   const std::vector<schema::ColumnIdentifier>& schema,
   const QueryContext& context
) {
   std::vector<operators::MapNode::Assignment> group_by_fields;
   for (const auto& elem : set.elements) {
      auto column_name = groupByColumnName(*elem);
      CHECK_RHYDB_QUERY(
         std::ranges::none_of(
            group_by_fields,
            [&](const auto& field) { return field.output_column.name == column_name; }
         ),
         "group field '{}' is given more than once",
         column_name
      );
      auto expression =
         convertToScalar(*elem, schema, fmt::format("group field '{}'", column_name), context);
      group_by_fields.push_back({
         .output_column = {.name = column_name, .type = expression->type()},
         .expression = std::move(expression),
      });
   }
   return group_by_fields;
}

GroupByArgs parseGroupBySpecs(
   const BoundArguments& args,
   const std::vector<schema::ColumnIdentifier>& child_schema,
   const QueryContext& context
) {
   GroupByArgs result;

   // Parse by — a SetLiteral like {pango_lineage, S[10]}, or {} for a single global group
   const auto& by_expr = args.at("by");
   CHECK_RHYDB_QUERY(
      !std::holds_alternative<ast::RecordLiteral>(by_expr.value),
      "group by must be a set of scalar expressions like {pango_lineage, S[10]} "
      "(or {} for no grouping), "
      "aggregates go into aggs, e.g. group(by:={}, aggs:={count:=count()})"
   );
   const auto& set = extractSetLiteral(by_expr);
   result.group_by_fields = parseGroupByFields(set, child_schema, context);

   // Parse aggs — a RecordLiteral like {count:=count()}
   const auto& agg_expr = args.at("aggs");
   CHECK_RHYDB_QUERY(
      std::holds_alternative<ast::RecordLiteral>(agg_expr.value),
      "group aggs must be a record literal like {count:=count()}"
   );
   const auto& record = std::get<ast::RecordLiteral>(agg_expr.value);
   for (const auto& field : record.fields) {
      result.aggregates.push_back(parseAggregateDefinition(field, child_schema));
   }

   return result;
}

std::vector<std::string> names(const std::vector<schema::ColumnIdentifier>& schema) {
   std::vector<std::string> names;
   names.reserve(schema.size());
   for (const auto& col : schema) {
      names.push_back(col.name);
   }
   return names;
}

std::vector<std::string> namesWithTypes(const std::vector<schema::ColumnIdentifier>& schema) {
   std::vector<std::string> result;
   result.reserve(schema.size());
   for (const auto& col : schema) {
      result.push_back(fmt::format("{}:{}", col.name, dataTypeToString(col.type)));
   }
   return result;
}

OrderByField parseOrderByField(
   const ast::Expression& expression,
   const std::vector<schema::ColumnIdentifier>& child_schema
) {
   if (std::holds_alternative<ast::Identifier>(expression.value)) {
      const auto identifier_name = extractIdentifierName(expression);
      auto found =
         std::ranges::find_if(child_schema.begin(), child_schema.end(), [&](const auto& col) {
            return col.name == identifier_name;
         });
      CHECK_RHYDB_QUERY(
         found != child_schema.end(),
         "OrderByField {} is not contained in the result of this operation. "
         "Allowed values are {}.",
         identifier_name,
         fmt::join(names(child_schema), ", ")
      );
      return {.field = *found, .ascending = true};
   }
   if (std::holds_alternative<ast::FunctionCall>(expression.value)) {
      const auto& call = std::get<ast::FunctionCall>(expression.value);
      CHECK_RHYDB_QUERY(
         call.function_name == "asc" || call.function_name == "desc",
         "order field must be an identifier or asc()/desc() call, got '{}' at {}:{}",
         call.function_name,
         expression.location.line,
         expression.location.column
      );
      CHECK_RHYDB_QUERY(
         call.positional_arguments.size() == 1 && call.named_arguments.empty(),
         "{}() expects exactly one argument",
         call.function_name
      );
      const auto identifier_name = extractIdentifierName(*call.positional_arguments[0].value);
      auto found =
         std::ranges::find_if(child_schema.begin(), child_schema.end(), [&](const auto& col) {
            return col.name == identifier_name;
         });
      CHECK_RHYDB_QUERY(
         found != child_schema.end(),
         "OrderByField {} is not contained in the result of this operation. "
         "Allowed values are {}.",
         identifier_name,
         fmt::join(names(child_schema), ", ")
      );
      return {.field = *found, .ascending = call.function_name == "asc"};
   }
   throw IllegalQueryException(
      "order field must be an identifier or asc()/desc() call at {}:{}",
      expression.location.line,
      expression.location.column
   );
}

std::vector<OrderByField> parseOrderByFields(
   const ast::Expression& expression,
   const std::vector<schema::ColumnIdentifier>& child_schema
) {
   const auto& set = extractSetLiteral(expression);
   std::vector<OrderByField> fields;
   for (const auto& elem : set.elements) {
      auto order_by_field = parseOrderByField(*elem, child_schema);
      fields.push_back(order_by_field);
   }
   return fields;
}

namespace {

/// Visitor that extracts the reference sequence / dictionary string for a sequence column.
/// Returns std::nullopt for column types that do not require decompression.
class ColumnToReferenceSequenceVisitor {
  public:
   template <Column ColumnType>
   std::optional<std::string> operator()(
      const schema::TableSchema& /*table_schema*/,
      const schema::ColumnIdentifier& /*column_identifier*/
   ) {
      return std::nullopt;
   }
};

template <>
std::optional<std::string> ColumnToReferenceSequenceVisitor::operator()<SequenceColumn<Nucleotide>>(
   const schema::TableSchema& table_schema,
   const schema::ColumnIdentifier& column_identifier
) {
   auto* metadata =
      table_schema.getColumnMetadata<SequenceColumn<Nucleotide>>(column_identifier.name).value();
   return Nucleotide::sequenceToString(metadata->reference_sequence);
}

template <>
std::optional<std::string> ColumnToReferenceSequenceVisitor::operator()<SequenceColumn<AminoAcid>>(
   const schema::TableSchema& table_schema,
   const schema::ColumnIdentifier& column_identifier
) {
   auto* metadata =
      table_schema.getColumnMetadata<SequenceColumn<AminoAcid>>(column_identifier.name).value();
   return AminoAcid::sequenceToString(metadata->reference_sequence);
}

template <>
std::optional<std::string> ColumnToReferenceSequenceVisitor::operator()<ZstdCompressedStringColumn>(
   const schema::TableSchema& table_schema,
   const schema::ColumnIdentifier& column_identifier
) {
   auto* metadata =
      table_schema.getColumnMetadata<ZstdCompressedStringColumn>(column_identifier.name).value();
   return metadata->dictionary_string;
}

operators::QueryNodePtr wrapWithDecompressIfNeeded(
   operators::QueryNodePtr node,
   const std::shared_ptr<schema::TableSchema>& table_schema
) {
   std::vector<operators::MapNode::Assignment> assignments;
   for (const auto& col : node->getOutputSchema()) {
      if (!schema::isSequenceColumn(col.type)) {
         continue;
      }
      auto reference =
         storage::column::visit(col.type, ColumnToReferenceSequenceVisitor{}, *table_schema, col);
      if (reference.has_value()) {
         assignments.push_back({
            .output_column = {.name = col.name, .type = DataType::STRING},
            .expression = std::make_unique<scalar_expressions::ZstdDecompressScalar>(
               std::make_unique<scalar_expressions::FieldRef>(col), std::move(reference).value()
            ),
         });
      }
   }
   if (assignments.empty()) {
      return node;
   }
   return std::make_unique<operators::MapNode>(std::move(node), std::move(assignments));
}

/// The maximum summed depth (ast::Expression::depth) of the queries of nested views, with the
/// standard library expanded in them. The parser
/// bounds the depth of each query, but not the number of views nested in each other, so this bounds
/// the recursion of the conversion through nested views. As ExpansionLimits::max_depth.
constexpr uint32_t MAX_NESTED_VIEW_DEPTH = 200;

/// Whether the error `message` already names the view(s) where it occurred: an error in a nested
/// view, or a cycle of views.
bool namesTheViews(std::string_view message) {
   return message.starts_with("in view '") || message.starts_with("the view '");
}

/// Records a view as being expanded in QueryContext::views_in_expansion while its query is
/// converted, and removes it again afterwards, also if the conversion throws.
class ViewExpansionGuard {
  public:
   ViewExpansionGuard(ViewsInExpansion& views, std::string name)
       : views_(views),
         depth_before_(views.depth) {
      views_.names.push_back(std::move(name));
   }

   ~ViewExpansionGuard() {
      views_.names.pop_back();
      views_.depth = depth_before_;
   }

   ViewExpansionGuard(const ViewExpansionGuard&) = delete;
   ViewExpansionGuard& operator=(const ViewExpansionGuard&) = delete;
   ViewExpansionGuard(ViewExpansionGuard&&) = delete;
   ViewExpansionGuard& operator=(ViewExpansionGuard&&) = delete;

  private:
   ViewsInExpansion& views_;
   uint32_t depth_before_;
};

/// Expands the standard library in the query of `view` and converts it in place of the name of the
/// view. An error is attributed to the
/// innermost view in which it occurred. Throws if the view refers to itself, directly or through
/// other views, or if the views nest too deeply.
// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr expandView(const ViewDefinition& view, const QueryContext& context) {
   auto& views = context.views_in_expansion;
   const auto earlier = std::ranges::find(views.names, view.name);
   if (earlier != views.names.end()) {
      std::vector<std::string> cycle{earlier, views.names.end()};
      cycle.push_back(view.name);
      throw IllegalQueryException(
         "the view '{}' refers to itself: {}", view.name, fmt::join(cycle, " -> ")
      );
   }
   const ViewExpansionGuard guard{views, view.name};
   try {
      CHECK_RHYDB_QUERY(view.definition.has_value(), "{}", view.definition.error());
      const auto query =
         expandFunctionDefinitions(*view.definition.value()->body, standardLibrary());
      views.depth += query->depth;
      CHECK_RHYDB_QUERY(
         views.depth <= MAX_NESTED_VIEW_DEPTH,
         "the queries of the nested views {} have a combined nesting depth of {}, the maximum is "
         "{}",
         fmt::join(views.names, " -> "),
         views.depth,
         MAX_NESTED_VIEW_DEPTH
      );
      return convertExpression(*query, context);
   } catch (const IllegalQueryException& exception) {
      if (namesTheViews(exception.what())) {
         throw;
      }
      throw IllegalQueryException("in view '{}': {}", view.name, exception.what());
   }
}

/// Converts a name in place of a table: scans the table, or expands the view, of that name.
// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr buildScanNode(const ast::Expression& ast, const QueryContext& context) {
   const auto& name = std::get<ast::Identifier>(ast.value).name;
   auto relation = context.catalog.find(name);
   CHECK_RHYDB_QUERY(relation.has_value(), "table '{}' not found in database", name);
   if (const auto* view = std::get_if<ViewDefinition>(&*relation)) {
      return expandView(*view, context);
   }
   return makeTableScan(
      std::get<std::shared_ptr<storage::Table>>(*relation),
      std::make_unique<scalar_expressions::BoolLiteral>(true)
   );
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleFilter(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   auto filter_expr = convertToFilter(args.at("condition"), child->getOutputSchema(), context);
   return std::make_unique<operators::FilterNode>(std::move(child), std::move(filter_expr));
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleSchema(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   return std::make_unique<operators::SchemaNode>(std::move(child));
}

operators::QueryNodePtr handleTables(
   const BoundArguments& /*args*/,
   const QueryContext& /*context*/
) {
   return std::make_unique<operators::TablesNode>();
}

operators::QueryNodePtr handleTable(const BoundArguments& args, const QueryContext& context) {
   return buildTableLiteralNode(args, context);
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleGroupBy(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   auto child_schema = child->getOutputSchema();

   auto [group_by_assignments, aggregates] = parseGroupBySpecs(args, child_schema, context);

   std::vector<schema::ColumnIdentifier> group_by_fields;
   group_by_fields.reserve(group_by_assignments.size());
   for (const auto& assignment : group_by_assignments) {
      group_by_fields.push_back(assignment.output_column);
   }
   if (!group_by_assignments.empty()) {
      child =
         std::make_unique<operators::MapNode>(std::move(child), std::move(group_by_assignments));
   }
   return std::make_unique<operators::AggregateNode>(
      std::move(child), std::move(group_by_fields), std::move(aggregates)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleProject(const BoundArguments& args, const QueryContext& context) {
   const auto& field_argument = args.at("expressions");
   const std::vector<std::string> field_names =
      holds_alternative<ast::Identifier>(field_argument.value)
         ? std::vector{extractIdentifierName(field_argument)}
         : extractSetOfIdentifiers(field_argument);
   auto child = convertExpression(args.at("input"), context);
   auto child_schema = child->getOutputSchema();
   std::vector<schema::ColumnIdentifier> fields;
   for (const auto& name : field_names) {
      auto found =
         std::ranges::find_if(child_schema, [&](const auto& col) { return col.name == name; });
      CHECK_RHYDB_QUERY(
         found != child_schema.end(),
         "project field '{}' is not present in the input's output schema",
         name
      );
      fields.emplace_back(name, found->type);
   }
   return std::make_unique<operators::ProjectNode>(std::move(child), std::move(fields));
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleProjectout(const BoundArguments& args, const QueryContext& context) {
   const auto& field_argument = args.at("remove");
   const std::vector<std::string> remove_names =
      holds_alternative<ast::Identifier>(field_argument.value)
         ? std::vector{extractIdentifierName(field_argument)}
         : extractSetOfIdentifiers(field_argument);
   auto child = convertExpression(args.at("input"), context);
   auto child_schema = child->getOutputSchema();
   for (const auto& name : remove_names) {
      auto found =
         std::ranges::find_if(child_schema, [&](const auto& col) { return col.name == name; });
      CHECK_RHYDB_QUERY(
         found != child_schema.end(),
         "projectout field '{}' is not present in the input's output schema",
         name
      );
   }
   const std::unordered_set<std::string> remove_set(remove_names.begin(), remove_names.end());
   std::vector<schema::ColumnIdentifier> fields;
   for (const auto& col : child_schema) {
      if (!remove_set.contains(col.name)) {
         fields.push_back(col);
      }
   }
   return std::make_unique<operators::ProjectNode>(std::move(child), std::move(fields));
}

namespace {

using operators::MapNode;

/// Parses a single `name := value` assignment of a map() record. The assigned
/// value may be any scalar expression (see convertToScalar); the output column's
/// type is taken from that expression.
MapNode::Assignment parseMapAssignment(
   const ast::RecordField& field,
   const std::vector<schema::ColumnIdentifier>& child_schema,
   const QueryContext& context
) {
   auto expression = convertToScalar(
      *field.value, child_schema, fmt::format("map() field '{}'", field.name), context
   );
   return {
      .output_column = {.name = field.name, .type = expression->type()},
      .expression = std::move(expression),
   };
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleMap(const BoundArguments& args, const QueryContext& context) {
   const auto& expressions_argument = args.at("expressions");
   CHECK_RHYDB_QUERY(
      std::holds_alternative<ast::RecordLiteral>(expressions_argument.value),
      "map() expects a record of assignments like {x := 3, y := age}"
   );
   const auto& record = std::get<ast::RecordLiteral>(expressions_argument.value);
   CHECK_RHYDB_QUERY(!record.fields.empty(), "map() requires at least one assignment");

   auto child = convertExpression(args.at("input"), context);
   const auto child_schema = child->getOutputSchema();

   std::unordered_set<std::string> seen_output_names;
   std::vector<operators::MapNode::Assignment> assignments;
   assignments.reserve(record.fields.size());
   for (const auto& field : record.fields) {
      CHECK_RHYDB_QUERY(
         seen_output_names.insert(field.name).second,
         "map() assigns the output column '{}' more than once",
         field.name
      );
      assignments.push_back(parseMapAssignment(field, child_schema, context));
   }

   return std::make_unique<operators::MapNode>(std::move(child), std::move(assignments));
}

namespace {
constexpr std::string_view NUCLEOTIDE_MUTATIONS_FUNCTION_NAME = "mutations";
constexpr std::string_view AMINO_ACID_MUTATIONS_FUNCTION_NAME = "aminoAcidMutations";
}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleMutations(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   std::vector<std::string> sequence_names;
   if (const auto* seq_expr = args.get("sequenceNames")) {
      sequence_names = extractSetOfIdentifiers(*seq_expr);
   }
   auto min_proportion = extractNumericAsFloatLiteral(args.at("minProportion"));
   CHECK_RHYDB_QUERY(
      min_proportion >= 0 && min_proportion <= 1,
      "Invalid proportion: minProportion must be in interval [0.0, 1.0]"
   );
   std::vector<std::string> field_strings;
   if (const auto* expr = args.get("fields")) {
      field_strings = extractSetOfIdentifiers(*expr);
   }
   if (args.functionName() == NUCLEOTIDE_MUTATIONS_FUNCTION_NAME) {
      return std::make_unique<operators::UnresolvedMutationsNode<Nucleotide>>(
         std::move(child), std::move(sequence_names), min_proportion, std::move(field_strings)
      );
   }
   return std::make_unique<operators::UnresolvedMutationsNode<AminoAcid>>(
      std::move(child), std::move(sequence_names), min_proportion, std::move(field_strings)
   );
}

namespace {
constexpr std::string_view NUCLEOTIDE_INSERTIONS_FUNCTION_NAME = "insertions";
constexpr std::string_view AMINO_ACID_INSERTIONS_FUNCTION_NAME = "aminoAcidInsertions";
}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleInsertions(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   std::vector<std::string> sequence_names;
   if (const auto* seq_expr = args.get("sequenceNames")) {
      sequence_names = extractSetOfIdentifiers(*seq_expr);
   }
   if (args.functionName() == NUCLEOTIDE_INSERTIONS_FUNCTION_NAME) {
      return std::make_unique<operators::UnresolvedInsertionsNode<Nucleotide>>(
         std::move(child), std::move(sequence_names)
      );
   }
   return std::make_unique<operators::UnresolvedInsertionsNode<AminoAcid>>(
      std::move(child), std::move(sequence_names)
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleRandomize(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   uint32_t seed;
   auto seed_arg = args.getOptionalUint32("seed");
   if (seed_arg.has_value()) {
      seed = seed_arg.value();
   } else {
      seed = static_cast<uint32_t>(std::chrono::system_clock::now().time_since_epoch().count());
   }
   return std::make_unique<operators::OrderByNode>(
      std::move(child), std::vector<OrderByField>{}, seed
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleLimit(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   const uint32_t limit_val = extractUint32Literal(args.at("count"));
   CHECK_RHYDB_QUERY(limit_val > 0, "limit must be a positive number");
   auto offset = args.getOptionalUint32("offset");
   return std::make_unique<operators::FetchNode>(std::move(child), limit_val, offset);
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleOffset(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   uint32_t offset_val = extractUint32Literal(args.at("count"));
   return std::make_unique<operators::FetchNode>(std::move(child), std::nullopt, offset_val);
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleWithOrdinality(
   const BoundArguments& args,
   const QueryContext& context
) {
   auto child = convertExpression(args.at("input"), context);
   std::string column_name = "ordinality";
   if (const auto* as_arg = args.get("as")) {
      column_name = extractIdentifierName(*as_arg);
   }
   const auto child_schema = child->getOutputSchema();
   CHECK_RHYDB_QUERY(
      std::ranges::none_of(
         child_schema, [&](const auto& column) { return column.name == column_name; }
      ),
      "withOrdinality() cannot add the column '{}', the input already has a column with that name",
      column_name
   );
   return std::make_unique<operators::WithOrdinalityNode>(std::move(child), std::move(column_name));
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleOrderBy(const BoundArguments& args, const QueryContext& context) {
   auto child = convertExpression(args.at("input"), context);
   auto order_fields = parseOrderByFields(args.at("by"), child->getOutputSchema());
   return std::make_unique<operators::OrderByNode>(
      std::move(child), std::move(order_fields), std::nullopt
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleMostRecentCommonAncestor(
   const BoundArguments& args,
   const QueryContext& context
) {
   auto column_name = extractStringLiteral(args.at("column"));
   bool print_nodes_not_in_tree = false;
   if (const auto* expr = args.get("printNodesNotInTree")) {
      print_nodes_not_in_tree = extractBoolLiteral(*expr);
   }
   auto child = convertExpression(args.at("input"), context);
   return std::make_unique<operators::UnresolvedMostRecentCommonAncestorNode>(
      std::move(child), std::move(column_name), print_nodes_not_in_tree
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handlePhyloSubtree(
   const BoundArguments& args,
   const QueryContext& context
) {
   auto column_name = extractStringLiteral(args.at("column"));
   bool print_nodes_not_in_tree = false;
   bool contract_unary_nodes = true;
   if (const auto* expr = args.get("printNodesNotInTree")) {
      print_nodes_not_in_tree = extractBoolLiteral(*expr);
   }
   if (const auto* expr = args.get("contractUnaryNodes")) {
      contract_unary_nodes = extractBoolLiteral(*expr);
   }
   auto child = convertExpression(args.at("input"), context);
   return std::make_unique<operators::UnresolvedPhyloSubtreeNode>(
      std::move(child), std::move(column_name), print_nodes_not_in_tree, contract_unary_nodes
   );
}

namespace {

std::optional<schema::ColumnIdentifier> findColumnByName(
   const std::vector<schema::ColumnIdentifier>& schema,
   const std::string& name
) {
   auto found = std::ranges::find_if(schema, [&](const auto& col) { return col.name == name; });
   if (found == schema.end()) {
      return std::nullopt;
   }
   return *found;
}

struct JoinKeys {
   std::vector<schema::ColumnIdentifier> left;
   std::vector<schema::ColumnIdentifier> right;
};

enum class JoinSide : uint8_t { LEFT, RIGHT };

struct ResolvedJoinColumn {
   JoinSide side;
   schema::ColumnIdentifier column;
};

/// Resolves an operand of a join key comparison to the column it references and the input that
/// column belongs to. The inputs have disjoint column names, so that input is unique.
ResolvedJoinColumn resolveJoinColumn(
   const ScalarExpression& operand,
   const std::vector<schema::ColumnIdentifier>& left_schema,
   const SourceLocation& location
) {
   const auto* field = scalar_expressions::dynCast<scalar_expressions::FieldRef>(&operand);
   CHECK_RHYDB_QUERY(
      field != nullptr,
      "join() on-expression must compare column identifiers, got '{}' at {}",
      operand.toString(),
      location.toString()
   );
   const auto side = findColumnByName(left_schema, field->column.name).has_value()
                        ? JoinSide::LEFT
                        : JoinSide::RIGHT;
   return {.side = side, .column = field->column};
}

/// Adds the key pair of the join condition `first = second`, which must reference one column of
/// each input, both of the same type.
void addJoinKey(
   const ScalarExpression& first_operand,
   const ScalarExpression& second_operand,
   const std::vector<schema::ColumnIdentifier>& left_schema,
   const SourceLocation& location,
   JoinKeys& keys
) {
   auto first = resolveJoinColumn(first_operand, left_schema, location);
   auto second = resolveJoinColumn(second_operand, left_schema, location);
   CHECK_RHYDB_QUERY(
      first.side != second.side,
      "join() on-expression equality must reference one column from each input, but both '{}' and "
      "'{}' resolve to the same input at {}",
      first_operand.toString(),
      second_operand.toString(),
      location.toString()
   );
   CHECK_RHYDB_QUERY(
      exec_node::columnTypeToArrowType(first.column.type)
         ->Equals(*exec_node::columnTypeToArrowType(second.column.type)),
      "join() on-expression equality must reference equal column types from each input, but "
      "'{}' and '{}' have mismatching types {} and {} at {}",
      first_operand.toString(),
      second_operand.toString(),
      dataTypeToString(first.column.type),
      dataTypeToString(second.column.type),
      location.toString()
   );
   if (first.side == JoinSide::LEFT) {
      keys.left.push_back(std::move(first.column));
      keys.right.push_back(std::move(second.column));
   } else {
      keys.left.push_back(std::move(second.column));
      keys.right.push_back(std::move(first.column));
   }
}

/// Collects the join keys from the on-expression, converted like any other predicate: a
/// conjunction (&&) of key comparisons.
// NOLINTNEXTLINE(misc-no-recursion)
void collectJoinKeys(
   ScalarExpressionPtr condition,
   const std::vector<schema::ColumnIdentifier>& left_schema,
   const SourceLocation& location,
   JoinKeys& keys
) {
   using scalar_expressions::dynCast;
   if (auto* conjunction = dynCast<scalar_expressions::And>(condition.get())) {
      for (auto& child : conjunction->takeChildren()) {
         collectJoinKeys(std::move(child), left_schema, location, keys);
      }
      return;
   }
   const auto* comparison = dynCast<scalar_expressions::Comparison>(condition.get());
   CHECK_RHYDB_QUERY(
      comparison != nullptr || scalar_expressions::isA<scalar_expressions::Or>(condition.get()),
      "join() on-expression must be an equality between a left and a right column, or a "
      "conjunction (&&) of such equalities, at {}",
      location.toString()
   );
   CHECK_RHYDB_QUERY(
      comparison != nullptr && comparison->getComparator() == Comparator::EQUALS,
      "join() on-expression only supports equality (=) comparisons, optionally combined with "
      "'&&', at {}",
      location.toString()
   );
   addJoinKey(comparison->leftOperand(), comparison->rightOperand(), left_schema, location, keys);
}

arrow::acero::JoinType parseJoinType(const BoundArguments& args) {
   if (!args.has("type")) {
      return arrow::acero::JoinType::INNER;
   }
   const auto* type_expr = args.get("type");
   const auto name = extractIdentifierName(*type_expr);
   if (name == "inner") {
      return arrow::acero::JoinType::INNER;
   }
   if (name == "left") {
      return arrow::acero::JoinType::LEFT_OUTER;
   }
   if (name == "right") {
      return arrow::acero::JoinType::RIGHT_OUTER;
   }
   if (name == "full") {
      return arrow::acero::JoinType::FULL_OUTER;
   }
   if (name == "leftSemi") {
      return arrow::acero::JoinType::LEFT_SEMI;
   }
   if (name == "rightSemi") {
      return arrow::acero::JoinType::RIGHT_SEMI;
   }
   if (name == "leftAnti") {
      return arrow::acero::JoinType::LEFT_ANTI;
   }
   if (name == "rightAnti") {
      return arrow::acero::JoinType::RIGHT_ANTI;
   }
   throw IllegalQueryException(
      "invalid join type '{}'. Valid types are: inner, left, right, full, leftSemi, rightSemi, "
      "leftAnti, rightAnti",
      name
   );
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleJoin(const BoundArguments& args, const QueryContext& context) {
   auto left = convertExpression(args.at("left"), context);
   auto right = convertExpression(args.at("right"), context);

   auto left_schema = left->getOutputSchema();
   auto right_schema = right->getOutputSchema();

   // A join concatenates the columns of both inputs, so a name occurring on both sides would
   // produce a result with duplicate column names and make the on-expression ambiguous.
   std::vector<std::string> overlapping_names;
   for (const auto& left_column : left_schema) {
      if (findColumnByName(right_schema, left_column.name).has_value()) {
         overlapping_names.push_back(left_column.name);
      }
   }
   CHECK_RHYDB_QUERY(
      overlapping_names.empty(),
      "join() requires the two inputs to have disjoint column names, but the column(s) [{}] are "
      "present in both. Rename one side (e.g. via map()) before joining.",
      fmt::join(overlapping_names, ", ")
   );

   std::vector<schema::ColumnIdentifier> joined_schema = left_schema;
   std::ranges::copy(right_schema, std::back_inserter(joined_schema));
   const auto& on_expression = args.at("on");
   JoinKeys keys;
   collectJoinKeys(
      convertToFilter(on_expression, joined_schema, context),
      left_schema,
      on_expression.location,
      keys
   );
   CHECK_RHYDB_QUERY(
      !keys.left.empty(),
      "join() on-expression must contain at least one equality between a left and a right column"
   );

   const auto join_type = parseJoinType(args);

   return std::make_unique<operators::JoinNode>(
      std::move(left), std::move(right), std::move(keys.left), std::move(keys.right), join_type
   );
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleUnionAll(const BoundArguments& args, const QueryContext& context) {
   auto left = convertExpression(args.at("left"), context);
   auto right = convertExpression(args.at("right"), context);

   auto left_schema = left->getOutputSchema();
   auto right_schema = right->getOutputSchema();
   CHECK_RHYDB_QUERY(
      left_schema == right_schema,
      "unionall requires both inputs to have the same schema "
      "(same column names, types, and order). "
      "Left schema: [{}], right schema: [{}].",
      fmt::join(namesWithTypes(left_schema), ", "),
      fmt::join(namesWithTypes(right_schema), ", ")
   );

   return std::make_unique<operators::UnionAllNode>(std::move(left), std::move(right));
}

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr handleTransitiveClosure(
   const BoundArguments& args,
   const QueryContext& context
) {
   auto child = convertExpression(args.at("input"), context);
   auto from_column = extractIdentifierName(args.at("from"));
   auto to_column = extractIdentifierName(args.at("to"));
   bool include_vertices = false;
   if (const auto* expr = args.get("includeVertices")) {
      include_vertices = extractBoolLiteral(*expr);
   }
   // The vertices to start from are constant scalar expressions: they are converted against no
   // columns at all, so that a column reference is rejected.
   std::optional<std::vector<ScalarExpressionPtr>> starting_from;
   if (const auto* expr = args.get("startingFrom")) {
      const auto& set = extractSetLiteral(*expr);
      starting_from.emplace();
      starting_from->reserve(set.elements.size());
      for (const auto& element : set.elements) {
         auto vertex = convertToScalar(*element, {}, "a startingFrom vertex", context);
         CHECK_RHYDB_QUERY(
            vertex->type() == DataType::STRING,
            "a startingFrom vertex must be a string, but {} is of type {} at {}",
            element->toString(),
            dataTypeToString(vertex->type()),
            element->location.toString()
         );
         starting_from->push_back(std::move(vertex));
      }
   }

   return std::make_unique<operators::TransitiveClosureNode>(
      std::move(child),
      std::move(from_column),
      std::move(to_column),
      include_vertices,
      std::move(starting_from)
   );
}

}  // namespace

namespace {

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr convertExpressionWithoutDefinition(
   const ast::Expression& ast,
   const QueryContext& context
) {
   if (std::holds_alternative<ast::Identifier>(ast.value)) {
      return buildScanNode(ast, context);
   }

   CHECK_RHYDB_QUERY(
      std::holds_alternative<ast::FunctionCall>(ast.value),
      "expected table reference or function call at {}:{}",
      ast.location.line,
      ast.location.column
   );
   const auto& call = std::get<ast::FunctionCall>(ast.value);

   const auto* entry = FunctionRegistry::instance().findFunction(call.function_name);
   CHECK_RHYDB_QUERY(
      entry != nullptr,
      "unknown function '{}' at {}:{}",
      call.function_name,
      ast.location.line,
      ast.location.column
   );

   auto bound = bindArguments(
      call.function_name, entry->signature, call.positional_arguments, call.named_arguments
   );
   return entry->handler(bound, context);
}

}  // namespace

// NOLINTNEXTLINE(misc-no-recursion)
operators::QueryNodePtr convertExpression(const ast::Expression& ast, const QueryContext& context) {
   // NOLINTNEXTLINE(misc-no-recursion)
   return withDefinitionInErrors(ast, [&] {
      return convertExpressionWithoutDefinition(ast, context);
   });
}

// ========================================================================
// Public entry point
// ========================================================================

operators::QueryNodePtr convertToQueryTree(
   const ast::Expression& ast,
   const QueryContext& context
) {
   return convertExpression(ast, context);
}

operators::QueryNodePtr parseAndConvertToQueryTree(
   std::string_view query_string,
   const QueryContext& context
) {
   auto ast = parseQuery(query_string);
   return convertToQueryTree(*ast, context);
}

// ========================================================================
// Registry construction — signatures + handlers
// ========================================================================

// Shorthand helpers for building signatures
namespace {
ParameterDefinition pos(std::string name, bool required = true) {
   return {.name = std::move(name), .required = required, .positional = true};
}
ParameterDefinition named(std::string name, bool required = true) {
   return {.name = std::move(name), .required = required, .positional = false};
}
}  // namespace

FunctionRegistry::FunctionRegistry() {
   registerFunction("filter", {{pos("input"), pos("condition")}}, handleFilter);

   registerFunction("schema", {{pos("input")}}, handleSchema);

   registerFunction("tables", {{}}, handleTables);

   registerFunction("table", {{pos("rows")}}, handleTable);

   registerFunction("group", {{pos("input"), pos("by"), pos("aggs")}}, handleGroupBy);

   registerFunction("project", {{pos("input"), pos("expressions")}}, handleProject);

   registerFunction("projectout", {{pos("input"), pos("remove")}}, handleProjectout);

   registerFunction("map", {{pos("input"), pos("expressions")}}, handleMap);

   auto mutations_sig = FunctionSignature{
      {pos("input"), named("minProportion"), named("sequenceNames", false), named("fields", false)},
   };
   registerFunction(
      std::string{NUCLEOTIDE_MUTATIONS_FUNCTION_NAME}, mutations_sig, handleMutations
   );
   registerFunction(
      std::string{AMINO_ACID_MUTATIONS_FUNCTION_NAME}, mutations_sig, handleMutations
   );

   auto insertions_sig = FunctionSignature{{pos("input"), named("sequenceNames", false)}};
   registerFunction(
      std::string{NUCLEOTIDE_INSERTIONS_FUNCTION_NAME}, insertions_sig, handleInsertions
   );
   registerFunction(
      std::string{AMINO_ACID_INSERTIONS_FUNCTION_NAME}, insertions_sig, handleInsertions
   );

   registerFunction("randomize", {{pos("input"), named("seed", false)}}, handleRandomize);

   registerFunction("limit", {{pos("input"), pos("count")}}, handleLimit);

   registerFunction("offset", {{pos("input"), pos("count")}}, handleOffset);

   registerFunction("order", {{pos("input"), pos("by")}}, handleOrderBy);

   registerFunction("withOrdinality", {{pos("input"), named("as", false)}}, handleWithOrdinality);

   registerFunction(
      "mostRecentCommonAncestor",
      {{pos("input"), pos("column"), named("printNodesNotInTree", false)}},
      handleMostRecentCommonAncestor
   );

   registerFunction(
      "phyloSubtree",
      {
         {
            pos("input"),
            pos("column"),
            named("printNodesNotInTree", false),
            named("contractUnaryNodes", false),
         },
      },
      handlePhyloSubtree
   );

   registerFunction("unionall", {{pos("left"), pos("right")}}, handleUnionAll);

   registerFunction(
      "join", {{pos("left"), pos("right"), pos("on"), named("type", false)}}, handleJoin
   );

   registerFunction(
      "transitiveClosure",
      {
         {
            pos("input"),
            pos("from"),
            pos("to"),
            named("includeVertices", false),
            named("startingFrom", false),
         },
      },
      handleTransitiveClosure
   );
}

FunctionRegistry& FunctionRegistry::instance() {
   static FunctionRegistry registry;
   return registry;
}

ScalarFunctionRegistry::ScalarFunctionRegistry() {
   registerFunction("between", {{pos("column"), pos("from"), pos("to")}}, handleBetween);

   registerFunction("in", {{pos("column"), pos("values")}}, handleIn);

   registerFunction("is", {{pos("left"), pos("right")}}, handleIs);
   registerFunction("isNull", {{pos("column")}}, handleIsNull);
   registerFunction("isNotNull", {{pos("column")}}, handleIsNotNull);

   registerFunction(
      "lineage",
      {
         {
            pos("column"),
            pos("value"),
            pos("includeSublineages", false),
            pos("recombinantFollowingMode", false),
         },
      },
      handleLineage
   );

   registerFunction(
      "lineageFromTables",
      {
         {
            pos("column"),
            pos("value"),
            pos("lineages"),
            pos("aliases"),
            pos("includeSublineages", false),
            pos("recombinantFollowingMode", false),
         },
      },
      handleLineageFromTables
   );

   registerFunction("phyloDescendantOf", {{pos("column"), pos("node")}}, handlePhyloDescendantOf);

   registerFunction("like", {{pos("column"), pos("pattern")}}, handleLike);

   registerFunction("at", {{pos("input"), pos("position")}}, handleAt);
   registerFunction("isoWeek", {{pos("input")}}, handleIsoWeek);
   registerFunction("concat", {{pos("left"), pos("right")}}, handleConcat);
   registerFunction("hash", {{pos("input")}}, handleHash);
   registerFunction("bitwiseXor", {{pos("left"), pos("right")}}, handleBitwiseXor);
   registerFunction("coalesce", {{pos("left"), pos("right")}}, handleCoalesce);
   registerFunction("currentTime", {{}}, handleCurrentTime);

   auto symbol_equals_sig =
      FunctionSignature{{named("position"), named("symbol"), named("sequenceName")}};
   registerFunction("nucleotideEquals", symbol_equals_sig, handleSymbolEquals<Nucleotide>);
   registerFunction("aminoAcidEquals", symbol_equals_sig, handleSymbolEquals<AminoAcid>);

   auto has_mutation_sig = FunctionSignature{{named("position"), named("sequenceName")}};
   registerFunction("hasMutation", has_mutation_sig, handleHasMutation<Nucleotide>);
   registerFunction("hasAAMutation", has_mutation_sig, handleHasMutation<AminoAcid>);

   auto insertion_contains_sig =
      FunctionSignature{{named("position"), named("value"), named("sequenceName")}};
   registerFunction(
      "insertionContains", insertion_contains_sig, handleInsertionContains<Nucleotide>
   );
   registerFunction(
      "aminoAcidInsertionContains", insertion_contains_sig, handleInsertionContains<AminoAcid>
   );

   registerFunction("exact", {{pos("child")}}, handleExact);
   registerFunction("maybe", {{pos("child")}}, handleMaybe);

   registerFunction(
      "nOf", {{pos("count"), pos("children"), named("matchExactly", false)}}, handleNOf
   );

   auto mutation_profile_sig = FunctionSignature{
      {
         named("distance"),
         named("sequenceName"),
         named("querySequence", false),
         named("sequenceId", false),
         named("mutations", false),
      },
   };
   registerFunction(
      "nucleotideMutationProfile", mutation_profile_sig, handleMutationProfile<Nucleotide>
   );
   registerFunction(
      "aminoAcidMutationProfile", mutation_profile_sig, handleMutationProfile<AminoAcid>
   );
}

ScalarFunctionRegistry& ScalarFunctionRegistry::instance() {
   static ScalarFunctionRegistry registry;
   return registry;
}

operators::QueryNodePtr makeTableScan(
   const std::shared_ptr<storage::Table>& table,
   std::unique_ptr<ScalarExpression> filter
) {
   auto table_scan = std::make_unique<operators::TableScanNode>(
      table, std::move(filter), table->schema->getColumnIdentifiers()
   );
   return wrapWithDecompressIfNeeded(std::move(table_scan), table->schema);
}

}  // namespace rhydb::query_engine::saneql
