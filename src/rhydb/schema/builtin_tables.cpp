#include "rhydb/schema/builtin_tables.h"

#include <string>

#include "rhydb/storage/column/string_column.h"

namespace rhydb::schema {

namespace {

std::shared_ptr<TableSchema> createReferenceGenomesTableSchema() {
   // No primary key: a nucleotide and an amino acid sequence may share a name, so only (name, type)
   // identifies a row.
   const ColumnIdentifier name_column{.name = "name", .type = DataType::STRING};
   // Either REFERENCE_GENOMES_NUCLEOTIDE_TYPE or REFERENCE_GENOMES_AMINO_ACID_TYPE.
   const ColumnIdentifier type_column{.name = "type", .type = DataType::STRING};
   const ColumnIdentifier sequence_column{.name = "sequence", .type = DataType::STRING};
   auto table_schema = std::make_shared<TableSchema>();
   for (const auto& column : {name_column, type_column, sequence_column}) {
      table_schema->column_metadata.emplace(
         column, std::make_shared<storage::column::StringColumnMetadata>(column.name)
      );
   }
   return table_schema;
}

std::shared_ptr<TableSchema> createLineageDefinitionsTableSchema() {
   const ColumnIdentifier column_name_column{
      .name = std::string{LINEAGE_DEFINITIONS_COLUMN_NAME_COLUMN},
      .type = DataType::STRING,
   };
   const ColumnIdentifier definition_column{
      .name = std::string{LINEAGE_DEFINITIONS_DEFINITION_COLUMN},
      .type = DataType::STRING,
   };
   auto table_schema = std::make_shared<TableSchema>();
   for (const auto& column : {column_name_column, definition_column}) {
      table_schema->column_metadata.emplace(
         column, std::make_shared<storage::column::StringColumnMetadata>(column.name)
      );
   }
   table_schema->primary_key = column_name_column;
   return table_schema;
}

std::shared_ptr<TableSchema> createViewDefinitionsTableSchema() {
   const ColumnIdentifier name_column{
      .name = std::string{VIEW_DEFINITIONS_NAME_COLUMN},
      .type = DataType::STRING,
   };
   const ColumnIdentifier query_column{
      .name = std::string{VIEW_DEFINITIONS_QUERY_COLUMN},
      .type = DataType::STRING,
   };
   auto table_schema = std::make_shared<TableSchema>();
   for (const auto& column : {name_column, query_column}) {
      table_schema->column_metadata.emplace(
         column, std::make_shared<storage::column::StringColumnMetadata>(column.name)
      );
   }
   table_schema->primary_key = name_column;
   return table_schema;
}

}  // namespace

std::map<TableName, std::shared_ptr<TableSchema>> getBuiltinTableSchemas() {
   std::map<TableName, std::shared_ptr<TableSchema>> result;
   result.emplace(
      TableName{std::string{REFERENCE_GENOMES_TABLE_NAME}}, createReferenceGenomesTableSchema()
   );
   result.emplace(
      TableName{std::string{LINEAGE_DEFINITIONS_TABLE_NAME}}, createLineageDefinitionsTableSchema()
   );
   result.emplace(
      TableName{std::string{VIEW_DEFINITIONS_TABLE_NAME}}, createViewDefinitionsTableSchema()
   );
   return result;
}

}  // namespace rhydb::schema
