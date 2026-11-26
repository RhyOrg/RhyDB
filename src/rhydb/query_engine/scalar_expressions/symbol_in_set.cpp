#include "rhydb/query_engine/scalar_expressions/symbol_in_set.h"

#include <memory>
#include <utility>
#include <vector>

#include <fmt/ranges.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/complement.h"
#include "rhydb/query_engine/filter/operators/has_symbol_in_set.h"
#include "rhydb/query_engine/filter/operators/index_scan.h"
#include "rhydb/query_engine/filter/operators/intersection.h"
#include "rhydb/query_engine/filter/operators/is_in_covered_region.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/selection.h"
#include "rhydb/query_engine/filter/operators/union.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/query_compilation_exception.h"
#include "rhydb/query_engine/query_parse_sequence_name.h"

using rhydb::storage::column::SequenceColumn;

namespace rhydb::query_engine::scalar_expressions {

template <typename SymbolType>
SymbolInSet<SymbolType>::SymbolInSet(
   schema::ColumnIdentifier column,
   uint32_t position_idx,
   std::vector<typename SymbolType::Symbol> symbols
)
    : column(std::move(column)),
      position_idx(position_idx),
      symbols(std::move(symbols)) {}

template <typename SymbolType>
std::string SymbolInSet<SymbolType>::toString() const {
   std::string symbols_string = fmt::format(
      "{}",
      fmt::join(
         symbols | std::views::transform([](SymbolType::Symbol symbol) {
            return SymbolType::symbolToChar(symbol);
         }),
         ", "
      )
   );

   return fmt::format(
      "({}:symbol at position {} in {{{}}})", column.name, position_idx + 1, symbols_string
   );
}

template <typename SymbolType>
std::vector<schema::ColumnIdentifier> SymbolInSet<SymbolType>::freeIUs() const {
   return {column};
}

namespace {

template <typename SymbolType>
std::vector<typename SymbolType::Symbol> negateSymbolsExcluding(
   const std::vector<typename SymbolType::Symbol>& symbols,
   typename SymbolType::Symbol excluded_symbol
) {
   std::vector<typename SymbolType::Symbol> result;
   for (const auto& symbol : SymbolType::SYMBOLS) {
      if (symbol == excluded_symbol) {
         continue;
      }
      if (std::find(symbols.begin(), symbols.end(), symbol) == symbols.end()) {
         result.push_back(symbol);
      }
   }
   return result;
}

template <typename SymbolType>
std::vector<typename SymbolType::Symbol> negateSymbols(
   const std::vector<typename SymbolType::Symbol>& symbols
) {
   std::vector<typename SymbolType::Symbol> result;
   for (const auto& symbol : SymbolType::SYMBOLS) {
      if (std::find(symbols.begin(), symbols.end(), symbol) == symbols.end()) {
         result.push_back(symbol);
      }
   }
   return result;
}

/// The rows that store one of `symbols` at `position_idx`, as views into the column's chunks
template <typename SymbolType>
Bitmap storedRowsWithSymbols(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols
) {
   return Bitmap::fromContainerViews(sequence_column.storedRowsWithSymbolsAt(
      position_idx,
      storage::sequence::SymbolSet<SymbolType>::of(
         std::span<const typename SymbolType::Symbol>{symbols}
      )
   ));
}

// To make the difference, we produce `Left & !Right`
std::unique_ptr<filter::operators::Operator> makeDifference(
   std::unique_ptr<filter::operators::Operator> left,
   std::unique_ptr<filter::operators::Operator> right,
   const storage::column::RowLayout& row_layout
) {
   filter::operators::OperatorVector non_negated_operators;
   non_negated_operators.push_back(std::move(left));
   filter::operators::OperatorVector negated_operators;
   negated_operators.push_back(std::move(right));
   return std::make_unique<filter::operators::Intersection>(
      std::move(non_negated_operators), std::move(negated_operators), row_layout
   );
}

// A row without a sequence has no value at any position, so a symbol filter evaluates to null on
// it: it is selected exactly if `with_null_rows`. Such a row is stored with an empty covered
// region, which makes it indistinguishable from a row that is merely not covered at this position.
// The compilations that start from the not-covered rows (`compileWithMissingSymbol*`) therefore
// already contain the null rows and need them removed without `with_null_rows`, whereas the ones
// that start from the covered rows or from the mutation index never contain them and need them
// added with `with_null_rows`.
template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> excludeNullSequences(
   std::unique_ptr<filter::operators::Operator> operator_,
   const SequenceColumn<SymbolType>& sequence_column,
   const storage::column::RowLayout& row_layout
) {
   Bitmap null_rows = sequence_column.nullRows();
   if (null_rows.isEmpty()) {
      return operator_;
   }
   return makeDifference(
      std::move(operator_),
      std::make_unique<filter::operators::IndexScan>(std::move(null_rows), row_layout),
      row_layout
   );
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> includeNullSequences(
   std::unique_ptr<filter::operators::Operator> operator_,
   const SequenceColumn<SymbolType>& sequence_column,
   const storage::column::RowLayout& row_layout
) {
   Bitmap null_rows = sequence_column.nullRows();
   if (null_rows.isEmpty()) {
      return operator_;
   }
   filter::operators::OperatorVector operators_for_union;
   operators_for_union.push_back(std::move(operator_));
   operators_for_union.push_back(
      std::make_unique<filter::operators::IndexScan>(std::move(null_rows), row_layout)
   );
   return std::make_unique<filter::operators::Union>(std::move(operators_for_union), row_layout);
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> compileWithMissingSymbolAndReference(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols,
   const storage::column::RowLayout& row_layout
) {
   // as the missing symbol and the reference symbol are included, we can just negate the other
   // symbols
   auto negated_symbols = negateSymbols<SymbolType>(symbols);
   auto bitmap = storedRowsWithSymbols(sequence_column, position_idx, negated_symbols);
   return std::make_unique<filter::operators::Complement>(
      std::make_unique<filter::operators::IndexScan>(std::move(bitmap), row_layout), row_layout
   );
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> compileWithMissingSymbol(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols,
   const storage::column::RowLayout& row_layout
) {
   // The missing symbol is included, so we start with the sequences with no coverage at this
   // position and then add the sequences with the mutation symbols
   auto bitmap = storedRowsWithSymbols(sequence_column, position_idx, symbols);

   filter::operators::OperatorVector operators_for_union;
   operators_for_union.push_back(
      std::make_unique<filter::operators::Selection>(
         std::make_unique<filter::operators::IsInCoveredRegion<SymbolType>>(
            sequence_column.chunks(),
            position_idx,
            filter::operators::IsInCoveredRegion<SymbolType>::Comparator::IS_NOT_COVERED
         ),
         row_layout
      )
   );
   operators_for_union.push_back(
      std::make_unique<filter::operators::IndexScan>(std::move(bitmap), row_layout)
   );
   return std::make_unique<filter::operators::Union>(std::move(operators_for_union), row_layout);
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> compileWithReference(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols,
   const storage::column::RowLayout& row_layout
) {
   // The reference symbol is included, so we start with the sequences with coverage at this
   // position and then remove the sequences with the negated mutation symbols
   auto negated_symbols = negateSymbolsExcluding<SymbolType>(symbols, SymbolType::SYMBOL_MISSING);
   auto bitmap = storedRowsWithSymbols(sequence_column, position_idx, negated_symbols);

   return makeDifference(
      std::make_unique<filter::operators::Selection>(
         std::make_unique<filter::operators::IsInCoveredRegion<SymbolType>>(
            sequence_column.chunks(),
            position_idx,
            filter::operators::IsInCoveredRegion<SymbolType>::Comparator::IS_COVERED
         ),
         row_layout
      ),
      std::make_unique<filter::operators::IndexScan>(std::move(bitmap), row_layout),
      row_layout
   );
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> compileOnlyMutations(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols,
   const storage::column::RowLayout& row_layout
) {
   // All our results are fully included in the vertical sequence index
   auto bitmap = storedRowsWithSymbols(sequence_column, position_idx, symbols);
   return std::make_unique<filter::operators::IndexScan>(std::move(bitmap), row_layout);
}

}  // namespace

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> compileSymbolInSet(
   const SequenceColumn<SymbolType>& sequence_column,
   uint32_t position_idx,
   const std::vector<typename SymbolType::Symbol>& symbols,
   const storage::column::RowLayout& row_layout,
   bool with_null_rows
) {
   CHECK_RHYDB_QUERY(
      position_idx < sequence_column.metadata->reference_sequence.size(),
      "SymbolInSet<{}> position is out of bounds {} > {}",
      SymbolType::SYMBOL_NAME,
      position_idx + 1,
      sequence_column.metadata->reference_sequence.size()
   );

   // Every chunk is stored against its own local reference. The compilations below treat the
   // reference symbol at the position alike in all chunks, so they apply if all chunks agree on
   // whether it is one of `symbols`; otherwise every chunk is evaluated against its own reference.
   const auto symbol_set = storage::sequence::SymbolSet<SymbolType>::of(
      std::span<const typename SymbolType::Symbol>{symbols}
   );
   bool some_chunk_includes_reference = false;
   bool some_chunk_excludes_reference = false;
   for (const auto& chunk : sequence_column.chunks()) {
      if (symbol_set.contains(chunk->reference().symbolAt(position_idx))) {
         some_chunk_includes_reference = true;
      } else {
         some_chunk_excludes_reference = true;
      }
   }
   if (some_chunk_includes_reference && some_chunk_excludes_reference) {
      return std::make_unique<filter::operators::Selection>(
         std::make_unique<filter::operators::HasSymbolInSet<SymbolType>>(
            &sequence_column.chunks(), position_idx, symbol_set, with_null_rows
         ),
         row_layout
      );
   }
   const bool includes_reference = some_chunk_includes_reference;

   const bool includes_missing_symbol =
      std::find(symbols.begin(), symbols.end(), SymbolType::SYMBOL_MISSING) != symbols.end();

   if (includes_missing_symbol) {
      auto filter_operator =
         includes_reference
            ? compileWithMissingSymbolAndReference(
                 sequence_column, position_idx, symbols, row_layout
              )
            : compileWithMissingSymbol(sequence_column, position_idx, symbols, row_layout);
      if (with_null_rows) {
         return filter_operator;
      }
      return excludeNullSequences(std::move(filter_operator), sequence_column, row_layout);
   }
   auto filter_operator =
      includes_reference ? compileWithReference(sequence_column, position_idx, symbols, row_layout)
                         : compileOnlyMutations(sequence_column, position_idx, symbols, row_layout);
   if (!with_null_rows) {
      return filter_operator;
   }
   return includeNullSequences(std::move(filter_operator), sequence_column, row_layout);
}

template std::unique_ptr<filter::operators::Operator> compileSymbolInSet<AminoAcid>(
   const SequenceColumn<AminoAcid>& sequence_column,
   uint32_t position_idx,
   const std::vector<AminoAcid::Symbol>& symbols,
   const storage::column::RowLayout& row_layout,
   bool with_null_rows
);
template std::unique_ptr<filter::operators::Operator> compileSymbolInSet<Nucleotide>(
   const SequenceColumn<Nucleotide>& sequence_column,
   uint32_t position_idx,
   const std::vector<Nucleotide::Symbol>& symbols,
   const storage::column::RowLayout& row_layout,
   bool with_null_rows
);

template <typename SymbolType>
std::unique_ptr<ScalarExpression> SymbolInSet<SymbolType>::rewrite(
   const storage::Table& /*table*/,
   AmbiguityMode /*mode*/
) const {
   throw QueryCompilationException(
      "Cannot rewrite SymbolInSet - this expression should only be created during query rewrites "
      "and not directly used"
   );
}

template <typename SymbolType>
std::unique_ptr<filter::operators::Operator> SymbolInSet<SymbolType>::compile(
   const storage::Table& table,
   bool with_null_rows
) const {
   const auto valid_sequence_name = validateSequenceName<SymbolType>(column.name, *table.schema);

   const auto& sequence_column = table.getColumn<typename SymbolType::Column>(valid_sequence_name);

   return compileSymbolInSet(
      sequence_column, position_idx, symbols, table.row_layout, with_null_rows
   );
}

template class SymbolInSet<AminoAcid>;
template class SymbolInSet<Nucleotide>;

}  // namespace rhydb::query_engine::scalar_expressions
