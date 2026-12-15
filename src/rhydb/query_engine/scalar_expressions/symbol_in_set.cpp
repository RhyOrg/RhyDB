#include "rhydb/query_engine/scalar_expressions/symbol_in_set.h"

#include <memory>
#include <span>
#include <utility>
#include <vector>

#include <fmt/ranges.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/filter/operators/operator.h"
#include "rhydb/query_engine/filter/operators/row_set_plan_operators.h"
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

   // The sequence storage plans which of its rows have one of `symbols` at the position, chunk by
   // chunk against each chunk's local reference; we only translate the plan into filter operators.
   const auto plan = sequence_column.planSymbolsAt(
      position_idx,
      storage::sequence::SymbolSet<SymbolType>::of(
         std::span<const typename SymbolType::Symbol>{symbols}
      ),
      with_null_rows
   );
   return filter::operators::compileRowSetPlan(plan, row_layout);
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
