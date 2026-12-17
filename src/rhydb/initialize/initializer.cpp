#include "rhydb/initialize/initializer.h"

#include <memory>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#include <fmt/ranges.h>
#include <spdlog/spdlog.h>
#include <nlohmann/json.hpp>

#include "evobench/evobench.hpp"
#include "rhydb/append/ndjson_line_reader.h"
#include "rhydb/append/table_inserter.h"
#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/common/phylo_tree.h"
#include "rhydb/database.h"
#include "rhydb/initialize/initialize_exception.h"
#include "rhydb/initialize/lineage_relation_table.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/column/column_metadata.h"
#include "rhydb/storage/column/data_type_visitor.h"
#include "rhydb/storage/column/dictionary_encoded_column.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/column/zstd_compressed_string_column.h"
#include "rhydb/storage/reference_genomes.h"

namespace rhydb::initialize {

namespace {

/// Throws if the name of the table `table_name`, a `kind` to be created, is taken by a table or a
/// view, as tables and views share a namespace.
void checkNameIsFree(
   std::string_view kind,
   const schema::TableName& table_name,
   const Database& database
) {
   const auto catalog = query_engine::Catalog::fromTables(database.tables);
   if (catalog.findView(table_name.getName()) != nullptr) {
      throw InitializeException(
         "Cannot create {} '{}': a view with that name already exists.", kind, table_name.getName()
      );
   }
   if (catalog.findTable(table_name.getName()) != nullptr) {
      throw InitializeException(
         "Cannot create {} '{}': a table with that name already exists.", kind, table_name.getName()
      );
   }
}

}  // namespace

void Initializer::createTableInDatabase(
   const schema::TableName& table_name,
   const config::InitializationFiles& initialization_files,
   Database& database
) {
   EVOBENCH_SCOPE("Initializer", "initializeDatabase");
   std::map<std::filesystem::path, common::LineageTreeAndIdMap> lineage_trees;
   for (const auto& file_path : initialization_files.getLineageDefinitionFilepaths()) {
      lineage_trees[file_path] =
         common::LineageTreeAndIdMap::fromLineageDefinitionFilePath(file_path);
   }

   common::PhyloTree phylo_tree_file;
   auto opt_path = initialization_files.getPhyloTreeFilepath();
   if (opt_path.has_value()) {
      phylo_tree_file = common::PhyloTree::fromFile(opt_path.value());
   }

   createTableInDatabase(
      table_name,
      config::DatabaseConfig::getValidatedConfigFromFile(
         initialization_files.getDatabaseConfigFilepath()
      ),
      ReferenceGenomes::readFromFile(initialization_files.getReferenceGenomeFilepath()),
      lineage_trees,
      phylo_tree_file,
      initialization_files.without_unaligned_sequences,
      database
   );
}

void Initializer::createTableInDatabase(
   const schema::TableName& table_name,
   const config::DatabaseConfig& database_config,
   const ReferenceGenomes& reference_genomes,
   const std::map<std::filesystem::path, common::LineageTreeAndIdMap>& lineage_trees,
   const common::PhyloTree& phylo_tree,
   bool without_unaligned_sequences,
   Database& database
) {
   checkNameIsFree("table", table_name, database);
   auto table_schema = createSchemaFromConfigFiles(
      database_config, reference_genomes, phylo_tree, without_unaligned_sequences
   );
   database.createTable(table_name, std::move(table_schema));

   fillReferenceGenomesTable(table_name, reference_genomes, database);
   fillColumnReferencesTable(table_name, reference_genomes, database);

   // Materialize the companion lineage relation and alias tables for every column with a lineage
   // definition, named as given by `preprocessedName`. This is where `lineage(...)` reads the
   // hierarchy from; the column itself stays a plain dictionary.
   std::vector<std::pair<std::string, std::string>> lineage_definitions;
   for (const auto& config_metadata : database_config.schema.metadata) {
      if (!config_metadata.generate_lineage_index.has_value()) {
         continue;
      }
      auto lineage_tree =
         findLineageTreeForName(lineage_trees, config_metadata.generate_lineage_index.value());
      if (!lineage_tree.has_value()) {
         auto keys =
            lineage_trees | std::views::keys |
            std::views::transform([](const std::filesystem::path& path) { return path.string(); });
         throw InitializeException(
            "Column '{}' has lineage tree '{}' configured, but did not find corresponding lineage "
            "tree in the provided lineageDefinitionFilenames: {}",
            config_metadata.name,
            config_metadata.generate_lineage_index.value(),
            fmt::join(keys, ",")
         );
      }
      const auto relation_table_name = preprocessedName(table_name, config_metadata.name);
      createLineageRelationTable(relation_table_name, lineage_tree.value(), database);
      createLineageAliasTable(relation_table_name, lineage_tree.value(), database);
      lineage_definitions.emplace_back(relation_table_name, lineage_tree.value().file);
   }
   fillLineageDefinitionsTable(lineage_definitions, database);
}

std::string Initializer::preprocessedName(
   const schema::TableName& table_name,
   std::string_view name
) {
   if (table_name == schema::TableName::getDefault()) {
      return std::string{name};
   }
   return fmt::format("{}_{}", table_name.getName(), name);
}

void Initializer::fillReferenceGenomesTable(
   const schema::TableName& preprocessed_table_name,
   const ReferenceGenomes& reference_genomes,
   Database& database
) {
   const std::string table_name_string{schema::REFERENCE_GENOMES_TABLE_NAME};
   const schema::TableName table_name{table_name_string};
   RHYDB_ASSERT(database.tables.contains(table_name));

   std::string ndjson;
   const auto append_rows = [&ndjson, &preprocessed_table_name](
                               const std::vector<std::string>& names,
                               const std::vector<std::string>& sequences,
                               std::string_view type
                            ) {
      for (size_t index = 0; index < names.size(); ++index) {
         const nlohmann::json line{
            {"name", preprocessedName(preprocessed_table_name, names.at(index))},
            {"type", type},
            {"sequence", sequences.at(index)},
         };
         ndjson += line.dump();
         ndjson += '\n';
      }
   };
   append_rows(
      reference_genomes.nucleotide_sequence_names,
      reference_genomes.raw_nucleotide_sequences,
      schema::REFERENCE_GENOMES_NUCLEOTIDE_TYPE
   );
   append_rows(
      reference_genomes.aa_sequence_names,
      reference_genomes.raw_aa_sequences,
      schema::REFERENCE_GENOMES_AMINO_ACID_TYPE
   );
   std::stringstream ndjson_stream{ndjson};
   rhydb::append::NdjsonLineReader ndjson_reader{ndjson_stream};
   rhydb::append::appendDataToTable(database.tables.at(table_name), ndjson_reader);
   SPDLOG_INFO(
      "Added {} rows to the reference genomes table '{}'",
      reference_genomes.nucleotide_sequence_names.size() +
         reference_genomes.aa_sequence_names.size(),
      table_name_string
   );
}

namespace {

std::shared_ptr<schema::TableSchema> createColumnReferencesTableSchema() {
   // No primary key: only (table_name, column_name) identifies a row.
   auto table_schema = std::make_shared<schema::TableSchema>();
   for (const auto column_name : {
           Initializer::COLUMN_REFERENCES_TABLE_NAME_COLUMN,
           Initializer::COLUMN_REFERENCES_COLUMN_NAME_COLUMN,
           Initializer::COLUMN_REFERENCES_REFERENCE_NAME_COLUMN,
           Initializer::COLUMN_REFERENCES_REFERENCE_TYPE_COLUMN,
        }) {
      const schema::ColumnIdentifier column{
         .name = std::string{column_name},
         .type = schema::DataType::STRING,
      };
      table_schema->column_metadata.emplace(
         column, std::make_shared<storage::column::StringColumnMetadata>(column.name)
      );
   }
   return table_schema;
}

}  // namespace

void Initializer::fillColumnReferencesTable(
   const schema::TableName& preprocessed_table_name,
   const ReferenceGenomes& reference_genomes,
   Database& database
) {
   const std::string table_name_string{COLUMN_REFERENCES_TABLE_NAME};
   const schema::TableName table_name{table_name_string};
   auto expected_schema = createColumnReferencesTableSchema();
   if (database.tables.contains(table_name)) {
      // Left by preprocessing an earlier table, or created by the user: only append to it if it
      // has the schema preprocessing would have given it.
      const auto& existing_schema = *database.tables.at(table_name)->schema;
      if (
         existing_schema.getColumnIdentifiers() != expected_schema->getColumnIdentifiers() ||
         existing_schema.primary_key.has_value()
      ) {
         throw InitializeException(
            "Cannot record the references of table '{}' in the table '{}': it already exists with "
            "a different schema.",
            preprocessed_table_name.getName(),
            table_name_string
         );
      }
   } else {
      database.createTable(table_name, std::move(expected_schema));
   }

   std::string ndjson;
   const auto append_rows = [&](const std::vector<std::string>& names, std::string_view type) {
      for (const auto& name : names) {
         const nlohmann::json line{
            {COLUMN_REFERENCES_TABLE_NAME_COLUMN, preprocessed_table_name.getName()},
            {COLUMN_REFERENCES_COLUMN_NAME_COLUMN, name},
            {
               COLUMN_REFERENCES_REFERENCE_NAME_COLUMN,
               preprocessedName(preprocessed_table_name, name),
            },
            {COLUMN_REFERENCES_REFERENCE_TYPE_COLUMN, type},
         };
         ndjson += line.dump();
         ndjson += '\n';
      }
   };
   append_rows(
      reference_genomes.nucleotide_sequence_names, schema::REFERENCE_GENOMES_NUCLEOTIDE_TYPE
   );
   append_rows(reference_genomes.aa_sequence_names, schema::REFERENCE_GENOMES_AMINO_ACID_TYPE);
   std::stringstream ndjson_stream{ndjson};
   rhydb::append::NdjsonLineReader ndjson_reader{ndjson_stream};
   rhydb::append::appendDataToTable(database.tables.at(table_name), ndjson_reader);
}

void Initializer::fillLineageDefinitionsTable(
   const std::vector<std::pair<std::string, std::string>>& lineage_definitions,
   Database& database
) {
   const std::string table_name_string{schema::LINEAGE_DEFINITIONS_TABLE_NAME};
   const schema::TableName table_name{table_name_string};
   RHYDB_ASSERT(database.tables.contains(table_name));

   std::string ndjson;
   for (const auto& [column_name, definition] : lineage_definitions) {
      const nlohmann::json line{
         {schema::LINEAGE_DEFINITIONS_COLUMN_NAME_COLUMN, column_name},
         {schema::LINEAGE_DEFINITIONS_DEFINITION_COLUMN, definition},
      };
      ndjson += line.dump();
      ndjson += '\n';
   }
   std::stringstream ndjson_stream{ndjson};
   rhydb::append::NdjsonLineReader ndjson_reader{ndjson_stream};
   rhydb::append::appendDataToTable(database.tables.at(table_name), ndjson_reader);
   SPDLOG_INFO(
      "Added {} rows to the lineage definitions table '{}'",
      lineage_definitions.size(),
      table_name_string
   );
}

void Initializer::createLineageRelationTable(
   std::string_view relation_table_name,
   const common::LineageTreeAndIdMap& lineage_tree,
   Database& database
) {
   const std::string table_name_string{relation_table_name};
   const schema::TableName table_name{table_name_string};
   checkNameIsFree("lineage relation table", table_name, database);

   const schema::ColumnIdentifier id_column{.name = "id", .type = schema::DataType::STRING};
   const schema::ColumnIdentifier lineage_column{
      .name = "lineage",
      .type = schema::DataType::STRING,
   };
   // The direct parent of `lineage` (null for a root). The transitive ancestry is walked from
   // these edges at query time rather than materialized.
   const schema::ColumnIdentifier parent_column{
      .name = "parent",
      .type = schema::DataType::STRING,
   };
   // True when `lineage` has more than one direct parent (an edge into a recombinant node).
   const schema::ColumnIdentifier is_recombinant_edge_column{
      .name = "is_recombinant_edge",
      .type = schema::DataType::BOOL,
   };
   // For a recombinant `lineage`, the most-recent common ancestor of its parents; null
   // otherwise.
   const schema::ColumnIdentifier recombinant_clade_ancestor_column{
      .name = "recombinant_clade_ancestor",
      .type = schema::DataType::STRING,
   };
   auto table_schema = std::make_shared<schema::TableSchema>();
   table_schema->column_metadata.emplace(
      id_column, std::make_shared<storage::column::StringColumnMetadata>(id_column.name)
   );
   table_schema->column_metadata.emplace(
      lineage_column, std::make_shared<storage::column::StringColumnMetadata>(lineage_column.name)
   );
   table_schema->column_metadata.emplace(
      parent_column, std::make_shared<storage::column::StringColumnMetadata>(parent_column.name)
   );
   table_schema->column_metadata.emplace(
      is_recombinant_edge_column,
      std::make_shared<storage::column::ColumnMetadata>(is_recombinant_edge_column.name)
   );
   table_schema->column_metadata.emplace(
      recombinant_clade_ancestor_column,
      std::make_shared<storage::column::StringColumnMetadata>(
         recombinant_clade_ancestor_column.name
      )
   );
   table_schema->primary_key = id_column;
   database.createTable(table_name, std::move(table_schema));

   const auto rows = buildLineageRelationRows(lineage_tree);
   std::string ndjson;
   size_t row_id = 0;
   for (const auto& row : rows) {
      const nlohmann::json line{
         {"id", std::to_string(row_id++)},
         {"lineage", row.lineage},
         {"parent", row.parent.has_value() ? nlohmann::json(*row.parent) : nlohmann::json(nullptr)},
         {"is_recombinant_edge", row.is_recombinant_edge},
         {
            "recombinant_clade_ancestor",
            row.recombinant_clade_ancestor.has_value()
               ? nlohmann::json(*row.recombinant_clade_ancestor)
               : nlohmann::json(nullptr),
         },
      };
      ndjson += line.dump();
      ndjson += '\n';
   }
   std::stringstream ndjson_stream{ndjson};
   rhydb::append::NdjsonLineReader ndjson_reader{ndjson_stream};
   rhydb::append::appendDataToTable(database.tables.at(table_name), ndjson_reader);
   SPDLOG_INFO("Built lineage relation table '{}' with {} rows", table_name_string, rows.size());
}

void Initializer::createLineageAliasTable(
   std::string_view relation_table_name,
   const common::LineageTreeAndIdMap& lineage_tree,
   Database& database
) {
   const std::string table_name_string = lineageAliasTableName(relation_table_name);
   const schema::TableName table_name{table_name_string};
   checkNameIsFree("lineage alias table", table_name, database);

   // Every alias occurs once, so it serves as the primary key.
   const schema::ColumnIdentifier alias_column{.name = "alias", .type = schema::DataType::STRING};
   // The canonical lineage that `alias` stands for.
   const schema::ColumnIdentifier lineage_column{
      .name = "lineage",
      .type = schema::DataType::STRING,
   };
   auto table_schema = std::make_shared<schema::TableSchema>();
   table_schema->column_metadata.emplace(
      alias_column, std::make_shared<storage::column::StringColumnMetadata>(alias_column.name)
   );
   table_schema->column_metadata.emplace(
      lineage_column, std::make_shared<storage::column::StringColumnMetadata>(lineage_column.name)
   );
   table_schema->primary_key = alias_column;
   database.createTable(table_name, std::move(table_schema));

   const auto rows = buildLineageAliasRows(lineage_tree);
   std::string ndjson;
   for (const auto& row : rows) {
      const nlohmann::json line{{"alias", row.alias}, {"lineage", row.lineage}};
      ndjson += line.dump();
      ndjson += '\n';
   }
   std::stringstream ndjson_stream{ndjson};
   rhydb::append::NdjsonLineReader ndjson_reader{ndjson_stream};
   rhydb::append::appendDataToTable(database.tables.at(table_name), ndjson_reader);
   SPDLOG_INFO("Built lineage alias table '{}' with {} rows", table_name_string, rows.size());
}

namespace {

struct ColumnMetadataInitializer {
   template <storage::column::Column ColumnType>
   void operator()(
      std::shared_ptr<storage::column::ColumnMetadata>& metadata,
      const config::DatabaseMetadata& config_metadata,
      const ReferenceGenomes& reference_genomes,
      const common::PhyloTree& phylo_tree_file
   );
};

template <>
void ColumnMetadataInitializer::operator()<storage::column::StringColumn>(
   std::shared_ptr<storage::column::ColumnMetadata>& metadata,
   const config::DatabaseMetadata& config_metadata,
   const ReferenceGenomes& /*reference_genomes*/,
   const common::PhyloTree& phylo_tree_file
) {
   if (config_metadata.phylo_tree_node_identifier) {
      metadata = std::make_shared<storage::column::StringColumn::Metadata>(
         config_metadata.name, phylo_tree_file
      );
   } else {
      metadata = std::make_shared<storage::column::StringColumn::Metadata>(config_metadata.name);
   }
}

template <>
void ColumnMetadataInitializer::operator()<storage::column::ZstdCompressedStringColumn>(
   std::shared_ptr<storage::column::ColumnMetadata>& /*metadata*/,
   const config::DatabaseMetadata& /*config_metadata*/,
   const ReferenceGenomes& /*reference_genomes*/,
   const common::PhyloTree& /*phylo_tree_file*/
) {
   RHYDB_PANIC("unaligned nucleotide sequences cannot be in config::DatabaseMetadata");
}

template <>
void ColumnMetadataInitializer::operator()<storage::column::SequenceColumn<Nucleotide>>(
   std::shared_ptr<storage::column::ColumnMetadata>& /*metadata*/,
   const config::DatabaseMetadata& /*config_metadata*/,
   const ReferenceGenomes& /*reference_genomes*/,
   const common::PhyloTree& /*phylo_tree_file*/
) {
   RHYDB_PANIC("nucleotides cannot be in config::DatabaseMetadata");
}

template <>
void ColumnMetadataInitializer::operator()<storage::column::SequenceColumn<AminoAcid>>(
   std::shared_ptr<storage::column::ColumnMetadata>& /*metadata*/,
   const config::DatabaseMetadata& /*config_metadata*/,
   const ReferenceGenomes& /*reference_genomes*/,
   const common::PhyloTree& /*phylo_tree_file*/
) {
   RHYDB_PANIC("amino acid cannot be in config::DatabaseMetadata");
}

template <storage::column::Column ColumnType>
void ColumnMetadataInitializer::operator()(
   std::shared_ptr<storage::column::ColumnMetadata>& metadata,
   const config::DatabaseMetadata& config_metadata,
   const ReferenceGenomes& /*reference_genomes*/,
   const common::PhyloTree& /*phylo_tree_file*/
) {
   metadata = std::make_shared<typename ColumnType::Metadata>(config_metadata.name);
}

void assertPrimaryKeyInMetadata(const rhydb::config::DatabaseConfig& database_config) {
   if (!database_config.schema.primary_key.has_value()) {
      return;
   }
   auto primary_key_metadata = std::ranges::find_if(
      database_config.schema.metadata, [&database_config](const auto& metadata) {
         return database_config.schema.primary_key.value() == metadata.name;
      }
   );
   if (primary_key_metadata == database_config.schema.metadata.end()) {
      throw InitializeException("The primary key is not contained in the metadata.");
   }
}

void assertPrimaryKeyOfTypeString(const rhydb::config::DatabaseConfig& database_config) {
   if (!database_config.schema.primary_key.has_value()) {
      return;
   }
   auto primary_key_metadata = std::ranges::find_if(
      database_config.schema.metadata, [&database_config](const auto& metadata) {
         return database_config.schema.primary_key.value() == metadata.name;
      }
   );
   auto primary_key_type = primary_key_metadata->getColumnType();
   if (primary_key_type != schema::DataType::STRING) {
      throw InitializeException(
         "The primary key must be of type STRING but it is of type {}",
         dataTypeToString(primary_key_type)
      );
   }
}

// TODO(#741) we prepend the unalignedSequence columns (which are using the type
// ZstdCompressedStringColumn) with 'unaligned_'. This should be cleaned up with a
// refactor and breaking change of the current input format.
const std::string UNALIGNED_NUCLEOTIDE_SEQUENCE_PREFIX = "unaligned_";

}  // namespace

std::shared_ptr<schema::TableSchema> Initializer::createSchemaFromConfigFiles(
   const config::DatabaseConfig& database_config,
   ReferenceGenomes reference_genomes,
   const common::PhyloTree& phylo_tree_file,
   bool without_unaligned_sequences
) {
   assertPrimaryKeyInMetadata(database_config);
   assertPrimaryKeyOfTypeString(database_config);

   const std::optional<schema::ColumnIdentifier> primary_key =
      database_config.schema.primary_key.transform([](const std::string& name) {
         return schema::ColumnIdentifier{.name = name, .type = schema::DataType::STRING};
      });

   std::map<schema::ColumnIdentifier, std::shared_ptr<storage::column::ColumnMetadata>>
      column_metadata;
   for (const auto& config_metadata : database_config.schema.metadata) {
      const schema::ColumnIdentifier column_identifier{
         .name = config_metadata.name,
         .type = config_metadata.getColumnType(),
      };
      std::shared_ptr<storage::column::ColumnMetadata> metadata;
      storage::column::visit(
         column_identifier.type,
         ColumnMetadataInitializer{},
         metadata,
         config_metadata,
         reference_genomes,
         phylo_tree_file
      );
      column_metadata.emplace(column_identifier, metadata);
   }

   for (size_t sequence_idx = 0; sequence_idx < reference_genomes.nucleotide_sequence_names.size();
        ++sequence_idx) {
      const auto& sequence_name = reference_genomes.nucleotide_sequence_names.at(sequence_idx);
      const auto& reference_sequence = reference_genomes.raw_nucleotide_sequences.at(sequence_idx);
      auto reference_symbols = ReferenceGenomes::stringToVector<Nucleotide>(reference_sequence);
      const schema::ColumnIdentifier column_identifier{
         .name = sequence_name,
         .type =
            schema::DataType::nucleotideSequence(static_cast<uint32_t>(reference_symbols.size())),
      };
      auto metadata = std::make_shared<storage::column::SequenceColumnMetadata<Nucleotide>>(
         sequence_name, std::move(reference_symbols)
      );
      column_metadata.emplace(column_identifier, std::move(metadata));

      if (!without_unaligned_sequences) {
         const schema::ColumnIdentifier column_identifier_unaligned{
            .name = UNALIGNED_NUCLEOTIDE_SEQUENCE_PREFIX + sequence_name,
            .type = schema::DataType::ZSTD_COMPRESSED_STRING,
         };
         auto metadata_unaligned =
            std::make_shared<storage::column::ZstdCompressedStringColumnMetadata>(
               sequence_name, reference_sequence
            );
         column_metadata.emplace(column_identifier_unaligned, std::move(metadata_unaligned));
      }
   }

   for (size_t sequence_idx = 0; sequence_idx < reference_genomes.aa_sequence_names.size();
        ++sequence_idx) {
      const auto& sequence_name = reference_genomes.aa_sequence_names.at(sequence_idx);
      const auto& reference_sequence = reference_genomes.raw_aa_sequences.at(sequence_idx);
      auto reference_symbols = ReferenceGenomes::stringToVector<AminoAcid>(reference_sequence);
      const schema::ColumnIdentifier column_identifier{
         .name = sequence_name,
         .type =
            schema::DataType::aminoAcidSequence(static_cast<uint32_t>(reference_symbols.size())),
      };
      auto metadata = std::make_shared<storage::column::SequenceColumnMetadata<AminoAcid>>(
         sequence_name, std::move(reference_symbols)
      );
      column_metadata.emplace(column_identifier, std::move(metadata));
   }

   return std::make_shared<schema::TableSchema>(column_metadata, primary_key);
}

std::optional<common::LineageTreeAndIdMap> Initializer::findLineageTreeForName(
   const std::map<std::filesystem::path, common::LineageTreeAndIdMap>& lineage_trees,
   const std::string& lineage_tree_name
) {
   for (const auto& [path, lineage_tree] : lineage_trees) {
      if (path.filename() == lineage_tree_name || path.filename() == lineage_tree_name + ".yaml") {
         return lineage_tree;
      }
   }
   return std::nullopt;
}

}  // namespace rhydb::initialize
