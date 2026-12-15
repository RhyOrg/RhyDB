#pragma once

#include <string>
#include <type_traits>
#include <vector>

#include <nlohmann/json.hpp>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/operators/insertions_node.h"
#include "rhydb/query_engine/operators/query_node.h"

namespace rhydb::query_engine::operators {

/// Placeholder for insertions action, resolved during pushdown.
template <typename SymbolType>
class UnresolvedInsertionsNode final : public UnaryNode {
  public:
   UnresolvedInsertionsNode(QueryNodePtr child, std::vector<std::string> sequence_names)
       : UnaryNode(std::move(child)),
         sequence_names_(std::move(sequence_names)) {}

   [[nodiscard]] const std::vector<std::string>& sequenceNames() const { return sequence_names_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override {
      using IN = InsertionsNode<SymbolType>;
      return {
         {.name = std::string(IN::POSITION_FIELD_NAME), .type = schema::DataType::INT32},
         {.name = std::string(IN::INSERTED_SYMBOLS_FIELD_NAME), .type = schema::DataType::STRING},
         {.name = std::string(IN::SEQUENCE_FIELD_NAME), .type = schema::DataType::STRING},
         {.name = std::string(IN::COUNT_FIELD_NAME), .type = schema::DataType::INT32},
      };
   }

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& /*plan*/,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& /*tables*/,
      const config::QueryOptions& /*query_options*/
   ) const override {
      throw std::runtime_error("UnresolvedInsertionsNode must be eliminated during pushdown");
   }

   [[nodiscard]] NodeKind kind() const override {
      if constexpr (std::is_same_v<SymbolType, rhydb::Nucleotide>) {
         return NodeKind::UNRESOLVED_INSERTIONS_NUCLEOTIDE;
      } else {
         return NodeKind::UNRESOLVED_INSERTIONS_AMINO_ACID;
      }
   }

   [[nodiscard]] nlohmann::json toJson() const override {
      return {
         {"type", nodeKindToString(kind())},
         {"sequenceNames", sequence_names_},
         {"child", child().toJson()},
      };
   }

  private:
   // The columns this node names are those of the table it is resolved against, not of its child
   void verifyColumnReferences() const override {}

   std::vector<std::string> sequence_names_;
};

}  // namespace rhydb::query_engine::operators
