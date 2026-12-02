#pragma once

#include <map>
#include <memory>
#include <string_view>
#include <type_traits>
#include <vector>

#include <arrow/result.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/scalar_expressions/scalar_expression.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::operators {

/// Aggregates SymbolType insertions for matching rows.
template <typename SymbolType>
class InsertionsNode final : public QueryNode {
  public:
   static constexpr std::string_view POSITION_FIELD_NAME = "position";
   static constexpr std::string_view INSERTED_SYMBOLS_FIELD_NAME = "insertedSymbols";
   static constexpr std::string_view SEQUENCE_FIELD_NAME = "sequenceName";
   static constexpr std::string_view COUNT_FIELD_NAME = "count";

   InsertionsNode(
      std::shared_ptr<storage::Table> table,
      std::unique_ptr<scalar_expressions::ScalarExpression> filter,
      std::vector<schema::ColumnIdentifier> sequence_columns
   )
       : table_(std::move(table)),
         filter_(std::move(filter)),
         sequence_columns_(std::move(sequence_columns)) {
      verifyColumnReferencesInDebugBuilds();
   }

   [[nodiscard]] const std::shared_ptr<storage::Table>& table() const { return table_; }
   [[nodiscard]] const scalar_expressions::ScalarExpression& filter() const { return *filter_; }
   [[nodiscard]] const std::vector<schema::ColumnIdentifier>& sequenceColumns() const {
      return sequence_columns_;
   }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override {
      std::vector<schema::ColumnIdentifier> fields;
      fields.emplace_back(std::string(POSITION_FIELD_NAME), schema::DataType::INT32);
      fields.emplace_back(std::string(INSERTED_SYMBOLS_FIELD_NAME), schema::DataType::STRING);
      fields.emplace_back(std::string(SEQUENCE_FIELD_NAME), schema::DataType::STRING);
      fields.emplace_back(std::string(COUNT_FIELD_NAME), schema::DataType::INT32);
      return fields;
   }

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& plan,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& tables,
      const config::QueryOptions& query_options
   ) const override;

   [[nodiscard]] NodeKind kind() const override {
      if constexpr (std::is_same_v<SymbolType, rhydb::Nucleotide>) {
         return NodeKind::INSERTIONS_NUCLEOTIDE;
      } else {
         return NodeKind::INSERTIONS_AMINO_ACID;
      }
   }

   [[nodiscard]] nlohmann::json toJson() const override;

  private:
   void verifyColumnReferences() const override;

   std::shared_ptr<storage::Table> table_;
   std::unique_ptr<scalar_expressions::ScalarExpression> filter_;
   std::vector<schema::ColumnIdentifier> sequence_columns_;
};

}  // namespace rhydb::query_engine::operators
