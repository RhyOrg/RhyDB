#include "rhydb/query_engine/scalar_expressions/comparison.h"

#include <algorithm>
#include <iterator>
#include <limits>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_set>
#include <utility>

#include <arrow/compute/api.h>
#include <fmt/format.h>
#include <roaring/roaring.hh>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/bitmap.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/query_engine/filter/operators/empty.h"
#include "rhydb/query_engine/filter/operators/index_scan.h"
#include "rhydb/query_engine/filter/operators/intersection.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/scalar_expressions/and.h"
#include "rhydb/query_engine/scalar_expressions/at.h"
#include "rhydb/query_engine/scalar_expressions/field_ref.h"
#include "rhydb/query_engine/scalar_expressions/is_null.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/query_engine/scalar_expressions/negation.h"
#include "rhydb/query_engine/scalar_expressions/or.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/query_engine/scalar_expressions/string_in_set.h"
#include "rhydb/query_engine/scalar_expressions/symbol_equals.h"
#include "rhydb/storage/column/binary_column.h"
#include "rhydb/storage/column/bool_column.h"
#include "rhydb/storage/column/date32_column.h"
#include "rhydb/storage/column/dictionary_encoded_column.h"
#include "rhydb/storage/column/float_column.h"
#include "rhydb/storage/column/int_column.h"
#include "rhydb/storage/column/string_column.h"

using rhydb::query_engine::filter::operators::Comparator;
using rhydb::query_engine::filter::operators::CompareToValueSelection;
using rhydb::query_engine::filter::operators::displayComparator;
using rhydb::query_engine::filter::operators::Empty;
using rhydb::query_engine::filter::operators::IndexScan;
using rhydb::query_engine::filter::operators::Intersection;
using rhydb::query_engine::filter::operators::Operator;
using rhydb::query_engine::filter::operators::OperatorVector;
using rhydb::query_engine::filter::operators::Selection;
using rhydb::schema::ColumnIdentifier;
using rhydb::storage::Table;
using rhydb::storage::column::Date32Column;
using rhydb::storage::column::DictionaryEncodedColumn;
using rhydb::storage::column::FloatColumn;
using rhydb::storage::column::Int32Column;
using rhydb::storage::column::Int64Column;
using rhydb::storage::column::StringColumn;

namespace rhydb::query_engine::scalar_expressions {

namespace {

/// A compilable comparison has exactly one column reference (FieldRef) and one
/// value operand. Returns the (column, value) pair for that shape together with
/// whether the column was on the right-hand side (so compile() can flip the
/// comparator), or nullopt when neither/both sides are column references.
struct ColumnAndValue {
   const FieldRef* column;
   const ScalarExpression* value;
   bool column_on_right;
};

std::optional<ColumnAndValue> splitColumnAndValue(
   const ScalarExpression* left,
   const ScalarExpression* right
) {
   const auto* left_field = dynCast<FieldRef>(left);
   const auto* right_field = dynCast<FieldRef>(right);
   if (left_field != nullptr && right_field == nullptr) {
      return ColumnAndValue{.column = left_field, .value = right, .column_on_right = false};
   }
   if (right_field != nullptr && left_field == nullptr) {
      return ColumnAndValue{.column = right_field, .value = left, .column_on_right = true};
   }
   return std::nullopt;
}

/// `sequence.at(position) <op> literal`: the `.at()` side reads a single position of a sequence
/// column and the other side is a string literal.
struct SequencePositionAndLiteral {
   ColumnIdentifier column;
   uint32_t position;
   const std::string* literal;
};

std::optional<SequencePositionAndLiteral> splitSequencePositionAndLiteral(
   const Table& table,
   const ScalarExpression* left,
   const ScalarExpression* right
) {
   const auto* at_expression = dynCast<At>(left);
   const auto* literal = dynCast<StringLiteral>(right);
   if (at_expression == nullptr || literal == nullptr) {
      at_expression = dynCast<At>(right);
      literal = dynCast<StringLiteral>(left);
   }
   if (at_expression == nullptr || literal == nullptr) {
      return std::nullopt;
   }
   const auto* field = dynCast<FieldRef>(at_expression->input.get());
   if (field == nullptr) {
      return std::nullopt;
   }
   // The FieldRef carries the type the column has in the query (sequences are read as strings),
   // so whether it is a sequence column is decided by the table's schema.
   auto table_column = table.schema->getColumn(field->column.name);
   if (!table_column.has_value() || !schema::isA<schema::SequenceType>(table_column->type)) {
      return std::nullopt;
   }
   return SequencePositionAndLiteral{
      .column = std::move(table_column.value()),
      .position = at_expression->position,
      .literal = &literal->value,
   };
}

/// False on rows that have a sequence and null on rows whose sequence is null - the value of a
/// position comparison that can never match. A plain `false` would be wrong under a negation, which
/// must not select the null rows.
std::unique_ptr<ScalarExpression> falseOrNullIfNull(const ColumnIdentifier& column) {
   ScalarExpressionVector children;
   children.emplace_back(std::make_unique<IsNull>(column));
   children.emplace_back(std::make_unique<NullLiteral>(schema::DataType::BOOL));
   return std::make_unique<And>(std::move(children));
}

/// True on rows that have a sequence and null on rows whose sequence is null - the value of a
/// position comparison that always matches. A `!isNull` would be false, not null, on the null rows,
/// so its negation would wrongly select them.
std::unique_ptr<ScalarExpression> trueOrNullIfNull(const ColumnIdentifier& column) {
   ScalarExpressionVector children;
   children.emplace_back(std::make_unique<Negation>(std::make_unique<IsNull>(column)));
   children.emplace_back(std::make_unique<NullLiteral>(schema::DataType::BOOL));
   return std::make_unique<Or>(std::move(children));
}

/// Rewrites `sequence.at(position) = 'X'` (or `<>`) into the symbol filters that `nucleotideEquals`
/// / `aminoAcidEquals` use, so the predicate is answered from the sequence index instead of
/// reconstructing every sequence. The result must match the Arrow evaluation of the comparison,
/// which compares the decoded (upper-case) character: a null sequence never matches, and a literal
/// that is not a decoded symbol character, as well as a position beyond the reference, never equals
/// the extracted character.
template <typename SymbolType>
std::unique_ptr<ScalarExpression> rewriteSequencePositionComparison(
   const Table& table,
   const SequencePositionAndLiteral& split,
   Comparator comparator,
   ScalarExpression::AmbiguityMode mode
) {
   const auto& sequence_column = table.getColumn<typename SymbolType::Column>(split.column.name);
   const uint32_t position_idx = split.position - 1;
   const bool in_bounds = position_idx < sequence_column.metadata->reference_sequence.size();
   const auto symbol =
      split.literal->size() == 1 ? SymbolType::charToSymbol(split.literal->front()) : std::nullopt;
   const bool is_decoded_symbol =
      symbol.has_value() && SymbolType::symbolToChar(symbol.value()) == split.literal->front();

   if (!in_bounds && split.literal->empty()) {
      if (comparator == Comparator::EQUALS) {
         return trueOrNullIfNull(split.column);
      }
      return falseOrNullIfNull(split.column);
   }
   if (!in_bounds || !is_decoded_symbol) {
      // The extracted character can never equal the literal, so `=` matches nothing and `<>`
      // matches every row that has a sequence.
      if (comparator == Comparator::EQUALS) {
         return falseOrNullIfNull(split.column);
      }
      return trueOrNullIfNull(split.column);
   }

   auto symbol_equals = std::make_unique<SymbolEquals<SymbolType>>(
      split.column, position_idx, SymbolOrDot<SymbolType>(symbol.value())
   );
   if (comparator == Comparator::EQUALS) {
      return symbol_equals->rewrite(table, mode);
   }

   // `<>` is the negation of `=`: like the Arrow evaluation, it is null on a null sequence
   return Negation(std::move(symbol_equals)).rewrite(table, mode);
}

/// Returns nullptr when the comparison is not a sequence-position comparison that can be rewritten.
std::unique_ptr<ScalarExpression> tryRewriteSequencePositionComparison(
   const Table& table,
   const ScalarExpression* left,
   const ScalarExpression* right,
   Comparator comparator,
   ScalarExpression::AmbiguityMode mode
) {
   if (comparator != Comparator::EQUALS && comparator != Comparator::NOT_EQUALS) {
      return nullptr;
   }
   auto split = splitSequencePositionAndLiteral(table, left, right);
   if (!split.has_value()) {
      return nullptr;
   }
   if (split->column.type->getKind() == Nucleotide::COLUMN_KIND) {
      return rewriteSequencePositionComparison<Nucleotide>(table, *split, comparator, mode);
   }
   return rewriteSequencePositionComparison<AminoAcid>(table, *split, comparator, mode);
}

Comparator flipComparator(Comparator comparator) {
   switch (comparator) {
      case Comparator::LESS:
         return Comparator::HIGHER;
      case Comparator::HIGHER:
         return Comparator::LESS;
      case Comparator::LESS_OR_EQUALS:
         return Comparator::HIGHER_OR_EQUALS;
      case Comparator::HIGHER_OR_EQUALS:
         return Comparator::LESS_OR_EQUALS;
      case Comparator::EQUALS:
      case Comparator::NOT_EQUALS:
         return comparator;
   }
   RHYDB_UNREACHABLE();
}

/// Evaluation of `actual <op> literal` for the dictionary fast path, with the same semantics as the
/// row-wise comparison of a plain column (lexicographic for strings).
template <typename T>
bool matchesComparator(const T& actual, Comparator comparator, const T& literal) {
   switch (comparator) {
      case Comparator::EQUALS:
         return actual == literal;
      case Comparator::NOT_EQUALS:
         return actual != literal;
      case Comparator::LESS:
         return actual < literal;
      case Comparator::HIGHER:
         return actual > literal;
      case Comparator::LESS_OR_EQUALS:
         return actual <= literal;
      case Comparator::HIGHER_OR_EQUALS:
         return actual >= literal;
   }
   RHYDB_UNREACHABLE();
}

/// The index scan of the rows in `matching`, and of the null rows of `column` (on which the
/// comparison is null) if `with_null_rows`. The null rows are only built when they are selected.
template <typename Column>
std::unique_ptr<Operator> compileIndexScan(
   const Table& table,
   Bitmap matching,
   const Column& column,
   bool with_null_rows
) {
   if (with_null_rows) {
      matching |= column.nullRows();
   }
   if (matching.isEmpty()) {
      return std::make_unique<Empty>(table.row_layout);
   }
   return std::make_unique<IndexScan>(std::move(matching), table.row_layout);
}

/// The comparison is null on rows where the column is null. They are selected if `with_null_rows`,
/// see `ScalarExpression::compile`.
template <typename ColumnType>
std::unique_ptr<Operator> compileTypedComparison(
   const Table& table,
   const std::string& column_name,
   Comparator comparator,
   std::string_view type_name,
   typename ColumnType::value_type value,
   bool with_null_rows
) {
   CHECK_RHYDB_QUERY(
      table.hasColumn<ColumnType>(column_name),
      "The column '{}' is not of type {}",
      column_name,
      type_name
   );
   return std::make_unique<Selection>(
      std::make_unique<CompareToValueSelection<ColumnType>>(
         table.getColumn<ColumnType>(column_name), comparator, value, with_null_rows
      ),
      table.row_layout
   );
}

/// `column <> literal` on a dictionary-encoded column. The excluded rows are those holding
/// the literal plus the null rows (unless `with_null_rows`), and both bitmaps are
/// already indexed - so this needs one lookup instead of unioning the bitmap of every other
/// distinct value, which matters on high-cardinality columns.
template <storage::column::DictionaryValueColumn ValueColumn>
std::unique_ptr<Operator> compileDictionaryInequality(
   const Table& table,
   const DictionaryEncodedColumn<ValueColumn>& dictionary_column,
   typename DictionaryEncodedColumn<ValueColumn>::Key literal,
   bool with_null_rows
) {
   auto literal_bitmap = dictionary_column.filter(literal);
   Bitmap null_rows = with_null_rows ? Bitmap{} : dictionary_column.nullRows();
   // The indexed value bitmaps are disjoint from the null bitmap
   const uint64_t excluded_rows =
      null_rows.cardinality() +
      (literal_bitmap == std::nullopt ? 0 : literal_bitmap->cardinality());
   if (excluded_rows == table.row_layout.numRows()) {
      return std::make_unique<Empty>(table.row_layout);
   }

   OperatorVector excluded;
   if (!null_rows.isEmpty()) {
      excluded.push_back(std::make_unique<IndexScan>(std::move(null_rows), table.row_layout));
   }
   if (literal_bitmap != std::nullopt) {
      excluded.push_back(std::make_unique<IndexScan>(std::move(*literal_bitmap), table.row_layout));
   }
   return Intersection::ofComplements(std::move(excluded), table.row_layout);
}

/// `column <op> literal` on a dictionary-encoded column, answered from its inverted index
template <storage::column::DictionaryValueColumn ValueColumn>
std::unique_ptr<Operator> compileDictionaryComparison(
   const Table& table,
   const DictionaryEncodedColumn<ValueColumn>& dictionary_column,
   Comparator comparator,
   typename DictionaryEncodedColumn<ValueColumn>::Key literal,
   bool with_null_rows
) {
   using Key = DictionaryEncodedColumn<ValueColumn>::Key;
   if (comparator == Comparator::EQUALS) {
      return compileIndexScan(
         table,
         dictionary_column.filter(literal).value_or(Bitmap{}),
         dictionary_column,
         with_null_rows
      );
   }

   if (comparator == Comparator::NOT_EQUALS) {
      return compileDictionaryInequality(table, dictionary_column, literal, with_null_rows);
   }

   // Bitmap-union fast path: every distinct dictionary value that matches the comparator
   // contributes its row bitmap. The indexed bitmaps are disjoint from the null bitmap.
   Bitmap unioned = dictionary_column.filterByIds([&](Idx dict_id) {
      return matchesComparator<Key>(dictionary_column.lookupValue(dict_id), comparator, literal);
   });
   return compileIndexScan(table, std::move(unioned), dictionary_column, with_null_rows);
}

std::unique_ptr<Operator> compileStringComparison(
   const Table& table,
   const std::string& column_name,
   Comparator comparator,
   const std::string& literal,
   bool with_null_rows
) {
   if (table.hasColumn<StringColumn>(column_name)) {
      // Equality on non-indexed string columns is always converted to StringInSet
      RHYDB_ASSERT(comparator != Comparator::EQUALS);
      const auto& string_column = table.getColumn<StringColumn>(column_name);
      return std::make_unique<Selection>(
         std::make_unique<CompareToValueSelection<StringColumn>>(
            string_column, comparator, literal, with_null_rows
         ),
         table.row_layout
      );
   }

   CHECK_RHYDB_QUERY(
      table.hasColumn<DictionaryEncodedColumn<StringColumn>>(column_name),
      "The column '{}' is not of type string",
      column_name
   );
   return compileDictionaryComparison(
      table,
      table.getColumn<DictionaryEncodedColumn<StringColumn>>(column_name),
      comparator,
      literal,
      with_null_rows
   );
}

/// Boolean columns keep a bitmap per truth value, so (in)equality is a plain index
/// scan. Ordering comparisons are not defined for booleans and are rejected.
std::unique_ptr<Operator> compileBoolComparison(
   const Table& table,
   const std::string& column_name,
   Comparator comparator,
   bool value,
   bool with_null_rows
) {
   // The column type is checked first so that comparing a non-bool column against a
   // bool literal reports the type mismatch rather than claiming the column is boolean.
   CHECK_RHYDB_QUERY(
      table.hasColumn<storage::column::BoolColumn>(column_name),
      "The column '{}' is not of type bool",
      column_name
   );
   CHECK_RHYDB_QUERY(
      comparator == Comparator::EQUALS || comparator == Comparator::NOT_EQUALS,
      "The comparison operators <,>,<=,>= are not supported for boolean column '{}'",
      column_name
   );
   const auto& bool_column = table.getColumn<storage::column::BoolColumn>(column_name);
   // `column <> true` selects the same rows as `column = false`. Null rows are neither
   // true nor false, the comparison is null on them, consistent with the other comparison
   // operators.
   const bool select_true_rows = (comparator == Comparator::EQUALS) == value;
   return compileIndexScan(
      table,
      select_true_rows ? bool_column.trueRows() : bool_column.falseRows(),
      bool_column,
      with_null_rows
   );
}

/// Integer literals are width-agnostic (kept as int64); routing to the actual
/// int32/int64 column and the int32 range check happen here, once the column
/// type is known.
std::unique_ptr<Operator> compileIntComparison(
   const Table& table,
   const std::string& column_name,
   Comparator comparator,
   int64_t value,
   bool with_null_rows
) {
   if (table.hasColumn<Int64Column>(column_name)) {
      return compileTypedComparison<Int64Column>(
         table, column_name, comparator, "int64", value, with_null_rows
      );
   }
   CHECK_RHYDB_QUERY(
      table.hasColumn<Int32Column>(column_name), "The column '{}' is not of type int", column_name
   );
   CHECK_RHYDB_QUERY(
      value >= std::numeric_limits<int32_t>::min() && value <= std::numeric_limits<int32_t>::max(),
      "Cannot cast {} to int32. Value out of range",
      value
   );
   return compileTypedComparison<Int32Column>(
      table, column_name, comparator, "int", static_cast<int32_t>(value), with_null_rows
   );
}

}  // namespace

void checkTimestampComparable(const ScalarExpression& left, const ScalarExpression& right) {
   // Arrow would silently cast e.g. a date to a timestamp, so a mix is rejected explicitly
   CHECK_RHYDB_QUERY(
      (left.type() == schema::DataType::TIMESTAMP) == (right.type() == schema::DataType::TIMESTAMP),
      "a timestamp can only be compared with a timestamp, but got {} and {}; cast the other "
      "side with e.g. '2026-12-16T09:03:15Z'::timestamp",
      schema::dataTypeToString(left.type()),
      schema::dataTypeToString(right.type())
   );
}

Comparison::Comparison(
   std::unique_ptr<ScalarExpression> left,
   std::unique_ptr<ScalarExpression> right,
   Comparator comparator
)
    : left(std::move(left)),
      right(std::move(right)),
      comparator(comparator) {
   checkTimestampComparable(*this->left, *this->right);
}

std::string Comparison::toString() const {
   return fmt::format(
      "{} {} {}", left->toString(), displayComparator(comparator), right->toString()
   );
}

std::vector<ColumnIdentifier> Comparison::freeIUs() const {
   std::vector<ColumnIdentifier> result = left->freeIUs();
   std::ranges::move(right->freeIUs(), std::back_inserter(result));
   return result;
}

arrow::Result<arrow::compute::Expression> Comparison::toArrowExpression() const {
   ARROW_ASSIGN_OR_RAISE(auto left_expression, left->toArrowExpression());
   ARROW_ASSIGN_OR_RAISE(auto right_expression, right->toArrowExpression());
   switch (comparator) {
      case Comparator::EQUALS:
         return arrow::compute::equal(left_expression, right_expression);
      case Comparator::NOT_EQUALS:
         return arrow::compute::not_equal(left_expression, right_expression);
      case Comparator::LESS:
         return arrow::compute::less(left_expression, right_expression);
      case Comparator::LESS_OR_EQUALS:
         return arrow::compute::less_equal(left_expression, right_expression);
      case Comparator::HIGHER:
         return arrow::compute::greater(left_expression, right_expression);
      case Comparator::HIGHER_OR_EQUALS:
         return arrow::compute::greater_equal(left_expression, right_expression);
   }
   RHYDB_UNREACHABLE();
}

std::unique_ptr<ScalarExpression> Comparison::rewrite(
   const Table& table,
   AmbiguityMode mode
) const {
   if (
      auto rewritten =
         tryRewriteSequencePositionComparison(table, left.get(), right.get(), comparator, mode)
   ) {
      return rewritten;
   }

   // Only equality is rewritten. A non-indexed string column has no per-value index,
   // so `column = 'value'` becomes a (single-element) StringInSet, which knows how to
   // scan it and which Or can merge with sibling StringInSets over the same column.
   // Dictionary-encoded columns and all other types are compiled directly.
   if (comparator != Comparator::EQUALS) {
      return clone();
   }

   auto split = splitColumnAndValue(left.get(), right.get());
   if (split.has_value()) {
      if (const auto* string_value = dynCast<StringLiteral>(split->value)) {
         const auto& column_name = split->column->column.name;
         CHECK_RHYDB_QUERY(
            table.schema->getColumn(column_name).has_value(),
            "The database does not contain the column '{}'",
            column_name
         );
         CHECK_RHYDB_QUERY(
            table.hasColumn<StringColumn>(column_name) ||
               table.hasColumn<DictionaryEncodedColumn<StringColumn>>(column_name),
            "The column '{}' is not of type string",
            column_name
         );
         if (table.hasColumn<StringColumn>(column_name)) {
            return std::make_unique<StringInSet>(
               split->column->column, std::unordered_set<std::string>{string_value->value}
            );
         }
      }
   }

   return clone();
}

std::unique_ptr<Operator> Comparison::compile(const Table& table, bool with_null_rows) const {
   auto split = splitColumnAndValue(left.get(), right.get());
   CHECK_RHYDB_QUERY(
      split.has_value(),
      "A Comparison expression can only be compiled to a filter when exactly one side is a column "
      "reference and the other a literal value"
   );
   const auto& column_name = split->column->column.name;
   const ScalarExpression* value = split->value;
   const Comparator effective_comparator =
      split->column_on_right ? flipComparator(comparator) : comparator;

   CHECK_RHYDB_QUERY(
      table.schema->getColumn(column_name).has_value(),
      "The database does not contain the column '{}'",
      column_name
   );

   if (const auto* int_value = dynCast<Int32Literal>(value)) {
      return compileIntComparison(
         table, column_name, effective_comparator, int_value->value, with_null_rows
      );
   }

   if (const auto* int_value = dynCast<Int64Literal>(value)) {
      return compileIntComparison(
         table, column_name, effective_comparator, int_value->value, with_null_rows
      );
   }

   if (const auto* float_value = dynCast<FloatLiteral>(value)) {
      return compileTypedComparison<FloatColumn>(
         table, column_name, effective_comparator, "float", float_value->value, with_null_rows
      );
   }

   if (const auto* date_value = dynCast<DateLiteral>(value)) {
      if (table.hasColumn<DictionaryEncodedColumn<Date32Column>>(column_name)) {
         return compileDictionaryComparison(
            table,
            table.getColumn<DictionaryEncodedColumn<Date32Column>>(column_name),
            effective_comparator,
            date_value->value,
            with_null_rows
         );
      }
      return compileTypedComparison<Date32Column>(
         table, column_name, effective_comparator, "date", date_value->value, with_null_rows
      );
   }

   if (const auto* string_value = dynCast<StringLiteral>(value)) {
      return compileStringComparison(
         table, column_name, effective_comparator, string_value->value, with_null_rows
      );
   }

   if (const auto* bool_value = dynCast<BoolLiteral>(value)) {
      return compileBoolComparison(
         table, column_name, effective_comparator, bool_value->value, with_null_rows
      );
   }

   if (const auto* binary_value = dynCast<BinaryLiteral>(value)) {
      // Byte-wise lexicographic, like Arrow's comparison of binary values
      return compileTypedComparison<storage::column::BinaryColumn>(
         table, column_name, effective_comparator, "binary", binary_value->value, with_null_rows
      );
   }

   throw IllegalQueryException(
      "Unsupported value type in comparison with column '{}': the value must be an int, float, "
      "date, string, bool, or binary literal",
      column_name
   );
}

}  // namespace rhydb::query_engine::scalar_expressions
