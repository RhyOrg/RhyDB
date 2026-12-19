#pragma once

#include <string>
#include <type_traits>
#include <vector>

#include <nlohmann/json_fwd.hpp>

#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/query_engine/operators/mutations_node.h"
#include "rhydb/query_engine/operators/query_node.h"

namespace rhydb::query_engine::operators {

/// Placeholder for mutations action, resolved during pushdown.
template <typename SymbolType>
class UnresolvedMutationsNode final : public UnaryNode {
  public:
   UnresolvedMutationsNode(
      QueryNodePtr child,
      std::vector<std::string> sequence_names,
      double min_proportion,
      std::vector<std::string> fields
   )
       : UnaryNode(std::move(child)),
         sequence_names_(std::move(sequence_names)),
         min_proportion_(min_proportion),
         fields_(std::move(fields)) {}

   [[nodiscard]] const std::vector<std::string>& sequenceNames() const { return sequence_names_; }
   [[nodiscard]] double minProportion() const { return min_proportion_; }
   [[nodiscard]] const std::vector<std::string>& fields() const { return fields_; }

   [[nodiscard]] std::vector<schema::ColumnIdentifier> getOutputSchema() const override {
      using rhydb::schema::DataType;
      using MN = MutationsNode<SymbolType>;
      const bool include_all = fields_.empty();
      auto has = [&](std::string_view name) -> bool {
         return include_all || std::ranges::find(fields_, name) != fields_.end();
      };
      std::vector<schema::ColumnIdentifier> output_fields;
      if (has(MN::MUTATION_FROM_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::MUTATION_FROM_FIELD_NAME), DataType::STRING);
      }
      if (has(MN::MUTATION_TO_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::MUTATION_TO_FIELD_NAME), DataType::STRING);
      }
      if (has(MN::SEQUENCE_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::SEQUENCE_FIELD_NAME), DataType::STRING);
      }
      if (has(MN::POSITION_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::POSITION_FIELD_NAME), DataType::INT32);
      }
      if (has(MN::PROPORTION_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::PROPORTION_FIELD_NAME), DataType::FLOAT);
      }
      if (has(MN::COVERAGE_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::COVERAGE_FIELD_NAME), DataType::INT32);
      }
      if (has(MN::COUNT_FIELD_NAME)) {
         output_fields.emplace_back(std::string(MN::COUNT_FIELD_NAME), DataType::INT32);
      }
      return output_fields;
   }

   [[nodiscard]] arrow::Result<arrow::acero::ExecNode*> addToExecPlan(
      arrow::acero::ExecPlan& /*plan*/,
      const std::map<schema::TableName, std::shared_ptr<storage::Table>>& /*tables*/,
      const config::QueryOptions& /*query_options*/
   ) const override {
      throw std::runtime_error("UnresolvedMutationsNode must be eliminated during pushdown");
   }

   [[nodiscard]] NodeKind kind() const override {
      if constexpr (std::is_same_v<SymbolType, rhydb::Nucleotide>) {
         return NodeKind::UNRESOLVED_MUTATIONS_NUCLEOTIDE;
      } else {
         return NodeKind::UNRESOLVED_MUTATIONS_AMINO_ACID;
      }
   }

   [[nodiscard]] nlohmann::json toJson() const override {
      return {
         {"type", nodeKindToString(kind())},
         {"sequenceNames", sequence_names_},
         {"minProportion", min_proportion_},
         {"fields", fields_},
         {"child", child().toJson()},
      };
   }

  private:
   // The columns this node names are those of the table it is resolved against, not of its child
   void verifyColumnReferences() const override {}

   std::vector<std::string> sequence_names_;
   double min_proportion_;
   std::vector<std::string> fields_;
};

}  // namespace rhydb::query_engine::operators
