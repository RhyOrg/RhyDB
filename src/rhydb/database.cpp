#include "rhydb/database.h"

#include <algorithm>
#include <expected>
#include <filesystem>
#include <fstream>
#include <map>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <variant>

#include <arrow/api.h>
#include <arrow/io/memory.h>
#include <arrow/ipc/writer.h>
#include <fmt/format.h>
#include <spdlog/spdlog.h>

#include "rhydb/append/append_exception.h"
#include "rhydb/append/table_inserter.h"
#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/data_version.h"
#include "rhydb/common/input_stream_wrapper.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/common/panic.h"
#include "rhydb/common/rhydb_directory.h"
#include "rhydb/common/version.h"
#include "rhydb/database_info.h"
#include "rhydb/persistence/exception.h"
#include "rhydb/query_engine/arrow_compute.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/command/write_command.h"
#include "rhydb/query_engine/exec_node/arrow_ipc_sink.h"
#include "rhydb/query_engine/exec_node/ndjson_sink.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/operators/query_node.h"
#include "rhydb/query_engine/operators/table_scan_node.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/rhyql/ast_to_query.h"
#include "rhydb/query_engine/rhyql/function_definitions.h"
#include "rhydb/query_engine/scalar_expressions/literal.h"
#include "rhydb/query_engine/view_definitions_table.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/schema/database_schema.h"
#include "rhydb/storage/column/sequence_column.h"
#include "rhydb/storage/column/string_column.h"

namespace {
template <typename SymbolType>
std::string symbolVectorToString(const std::vector<typename SymbolType::Symbol>& sequence) {
   const size_t size = sequence.size();
   std::string result;
   result.reserve(size);
   for (const auto& symbol : sequence) {
      auto character = SymbolType::symbolToChar(symbol);
      result += character;
   }
   return result;
}
}  // namespace

namespace rhydb {

namespace {

const std::string DATABASE_SCHEMA_FILENAME = "database_schema.silo";
const std::string DATA_VERSION_FILENAME = "data_version.silo";

std::string tableDataFilename(std::string_view table_name) {
   return fmt::format("{}.silo", table_name);
}

/// Throws if data may not be appended to the table `table_name` of `tables` (see
/// query_engine::whyNotWritable).
void checkAppendable(const storage::Tables& tables, std::string_view table_name) {
   if (auto reason = query_engine::whyNotWritable(tables, table_name)) {
      throw append::AppendException("cannot append: {}", *reason);
   }
}

}  // namespace

Database::Database() {
   query_engine::initializeArrowCompute();
   createMissingBuiltinTables();
}

Database::Database(schema::DatabaseSchema database_schema)
    : schema(std::move(database_schema)) {
   query_engine::initializeArrowCompute();
   for (const auto& [table_name, table_schema] : schema.tables) {
      tables.emplace(table_name, std::make_shared<storage::Table>(table_name, table_schema));
   }
   createMissingBuiltinTables();
}

void Database::createMissingBuiltinTables() {
   for (auto& [table_name, table_schema] : schema::getBuiltinTableSchemas()) {
      if (!tables.contains(table_name)) {
         createTable(table_name, std::move(table_schema));
      }
   }
}

std::expected<void, std::string> Database::validateTableName(std::string_view table_name) {
   if (table_name.empty()) {
      return std::unexpected{std::string{"a table name must not be empty"}};
   }
   const bool has_only_safe_characters = std::ranges::all_of(table_name, [](char character) {
      return (character >= 'a' && character <= 'z') || (character >= 'A' && character <= 'Z') ||
             (character >= '0' && character <= '9') || character == '_' || character == '-';
   });
   if (!has_only_safe_characters) {
      return std::unexpected{fmt::format(
         "the table name '{}' may only contain letters, digits, '_' and '-'", table_name
      )};
   }
   const auto data_filename = tableDataFilename(table_name);
   if (data_filename == DATABASE_SCHEMA_FILENAME || data_filename == DATA_VERSION_FILENAME) {
      return std::unexpected{fmt::format("the table name '{}' is reserved", table_name)};
   }
   return {};
}

void Database::createTable(
   schema::TableName table_name,
   std::shared_ptr<schema::TableSchema> table_schema
) {
   if (auto valid = validateTableName(table_name.getName()); !valid.has_value()) {
      throw std::runtime_error{fmt::format("Cannot create table: {}", valid.error())};
   }
   tables.emplace(table_name, std::make_shared<storage::Table>(table_name, table_schema));
   schema.tables.emplace(std::move(table_name), std::move(table_schema));
}

void Database::appendData(
   const schema::TableName& table_name,
   std::istream& input_stream,
   const append::ClusteredBufferingOptions& clustering_options
) {
   checkAppendable(tables, table_name.getName());
   rhydb::append::NdjsonLineReader input_data{input_stream};
   RHYDB_ASSERT(tables.contains(table_name));
   auto& table = tables.at(table_name);
   rhydb::append::appendDataToTable(table, input_data, clustering_options);
   updateDataVersion();
   SPDLOG_INFO("Database info: {}", getDatabaseInfo());
}

void Database::appendDataFromFile(const std::string& table_name, const std::string& file_path) {
   checkAppendable(tables, table_name);
   const auto input = InputStreamWrapper::openExactFile(file_path);
   rhydb::append::NdjsonLineReader input_data{input.getInputStream()};
   rhydb::append::appendDataToTable(tables.at(schema::TableName{table_name}), input_data);
   SPDLOG_INFO("Database info: {}", getDatabaseInfo());
}

void Database::appendDataFromString(const std::string& table_name, std::string json_string) {
   checkAppendable(tables, table_name);
   std::stringstream input_stream(std::move(json_string));
   rhydb::append::NdjsonLineReader input_data{input_stream};
   rhydb::append::appendDataToTable(tables.at(schema::TableName{table_name}), input_data);
}

using rhydb::query_engine::scalar_expressions::BoolLiteral;
using rhydb::query_engine::scalar_expressions::ScalarExpression;

void Database::printAllData(const std::string& table_name) const {
   auto table_iter = tables.find(schema::TableName{table_name});
   if (table_iter == tables.end()) {
      throw std::runtime_error{fmt::format("The database does not contain table {}", table_name)};
   }
   auto table = table_iter->second;

   std::vector<schema::ColumnIdentifier> all_columns = table->schema->getColumnIdentifiers();

   auto query_node = std::make_unique<query_engine::operators::TableScanNode>(
      table, std::make_unique<BoolLiteral>(true), std::move(all_columns)
   );

   auto query_plan = query_engine::Planner::planQuery(
      std::move(query_node),
      tables,
      config::RuntimeConfig::withDefaults().query_options,
      "printAllData"
   );
   query_engine::exec_node::NdjsonSink output_sink{&std::cout, query_plan.results_schema};
   query_plan.executeAndWrite(output_sink, /*timeout_in_seconds=*/100);
}

std::string Database::getNucleotideReferenceSequence(
   const std::string& table_name,
   const std::string& sequence_name
) {
   auto maybe_table_schema = schema.tables.find(schema::TableName{table_name});
   if (maybe_table_schema == schema.tables.end()) {
      throw std::runtime_error{fmt::format("The database does not contain table {}", table_name)};
   }
   const auto& table_schema = maybe_table_schema->second;

   auto maybe_sequence_column_metadata =
      table_schema->getColumnMetadata<storage::column::SequenceColumn<Nucleotide>>(sequence_name);
   if (maybe_sequence_column_metadata == std::nullopt) {
      SPDLOG_ERROR(
         "The database table {} does not contain the nucleotide sequence column {}",
         table_name,
         sequence_name
      );
      return {};
   }

   const auto& sequence_column_metadata = maybe_sequence_column_metadata.value();

   return symbolVectorToString<Nucleotide>(sequence_column_metadata->reference_sequence);
}

std::string Database::getAminoAcidReferenceSequence(
   const std::string& table_name,
   const std::string& sequence_name
) {
   auto maybe_table_schema = schema.tables.find(schema::TableName{table_name});
   if (maybe_table_schema == schema.tables.end()) {
      throw std::runtime_error{fmt::format("The database does not contain table {}", table_name)};
   }
   const auto& table_schema = maybe_table_schema->second;

   auto maybe_sequence_column_metadata =
      table_schema->getColumnMetadata<storage::column::SequenceColumn<AminoAcid>>(sequence_name);
   if (maybe_sequence_column_metadata == std::nullopt) {
      SPDLOG_ERROR(
         "The database table {} does not contain the amino acid sequence column {}",
         table_name,
         sequence_name
      );
      return {};
   }

   const auto& sequence_column_metadata = maybe_sequence_column_metadata.value();

   return symbolVectorToString<AminoAcid>(sequence_column_metadata->reference_sequence);
}

roaring::Roaring Database::getFilteredBitmap(
   const std::string& table_name,
   const std::string& filter
) {
   auto maybe_table = tables.find(schema::TableName{table_name});
   if (maybe_table == tables.end()) {
      SPDLOG_ERROR("The database does not contain the table {}", table_name);
      return {};
   }
   auto table = maybe_table->second;

   const auto catalog = query_engine::Catalog::fromTables(tables);
   auto ast =
      query_engine::rhyql::parseFilter(filter, catalog, query_engine::rhyql::findBuiltinSignature);
   auto filter_expression = query_engine::rhyql::convertToFilter(
      *ast,
      table->schema->getColumnIdentifiers(),
      query_engine::rhyql::QueryContext{.catalog = catalog}
   );

   auto rewritten_filter_expression =
      filter_expression->rewrite(*table, ScalarExpression::AmbiguityMode::NONE);
   auto filter_operator = rewritten_filter_expression->compile(*table, /*with_null_rows=*/false);
   roaring::Roaring bitmap = filter_operator->evaluate().toRoaring();
   return bitmap;
}

namespace {

void addTableStatisticsToDatabaseInfo(DatabaseInfo& database_info, const storage::Table& table) {
   // TODO(#743) try to analyze size accuracy relative to RSS
   for (const auto& [_, column] : table.columns) {
      std::visit(
         [&]<typename Column>(const Column& seq_column) {
            if constexpr (
               std::is_same_v<Column, storage::column::SequenceColumn<Nucleotide>> ||
               std::is_same_v<Column, storage::column::SequenceColumn<AminoAcid>>
            ) {
               auto info = seq_column.getInfo();
               database_info.vertical_bitmaps_size += info.vertical_bitmaps_size;
               database_info.horizontal_bitmaps_size += info.horizontal_bitmaps_size;
            }
         },
         column
      );
   }
   database_info.row_count += table.row_layout.numRows();
}

}  // namespace

DatabaseInfo Database::getDatabaseInfo() const {
   DatabaseInfo database_info{
      .version = rhydb::RELEASE_VERSION,
      .row_count = 0,
      .vertical_bitmaps_size = 0,
      .horizontal_bitmaps_size = 0,
   };
   const auto default_table = tables.find(schema::TableName::getDefault());
   if (default_table != tables.end()) {
      addTableStatisticsToDatabaseInfo(database_info, *default_table->second);
   }
   return database_info;
}

void Database::saveDatabaseState(const std::filesystem::path& save_directory) {
   if (getDataVersionTimestamp().value.empty()) {
      throw persistence::SaveDatabaseException(
         "Corrupted database (Data version is empty). Cannot save database."
      );
   }

   std::filesystem::create_directory(save_directory);
   if (!std::filesystem::exists(save_directory)) {
      auto error = fmt::format(
         "Could not create the directory '{}' which contains the saved databases outputs",
         save_directory.string()
      );
      SPDLOG_ERROR(error);
      throw persistence::SaveDatabaseException(error);
   }

   const std::filesystem::path versioned_save_directory =
      save_directory / getDataVersionTimestamp().value;
   SPDLOG_INFO("Saving database to '{}'", versioned_save_directory.string());

   if (std::filesystem::exists(versioned_save_directory)) {
      auto error = fmt::format(
         "In the output directory {} there already exists a file/folder with the name equal to "
         "the current data-version: {}",
         save_directory.string(),
         getDataVersionTimestamp().value
      );
      SPDLOG_ERROR(error);
      throw persistence::SaveDatabaseException(error);
   }

   std::filesystem::create_directory(versioned_save_directory);

   SPDLOG_INFO("Saving database schema");

   const auto database_schema_path = versioned_save_directory / DATABASE_SCHEMA_FILENAME;
   schema.saveToFile(database_schema_path);

   for (const auto& [table_name, table] : tables) {
      SPDLOG_DEBUG("Saving table data for table {}", table_name.getName());
      const std::filesystem::path table_file =
         versioned_save_directory / tableDataFilename(table_name.getName());
      table->saveData(table_file);
   }

   data_version_.saveToFile(versioned_save_directory / DATA_VERSION_FILENAME);
}

namespace {
DataVersion loadDataVersion(const std::filesystem::path& file_path) {
   if (!std::filesystem::is_regular_file(file_path)) {
      auto error = fmt::format("Input file {} could not be opened.", file_path.string());
      throw persistence::LoadDatabaseException(error);
   }
   auto data_version = DataVersion::fromFile(file_path);
   if (data_version == std::nullopt) {
      auto error_message = fmt::format(
         "Data version file {} did not contain a valid data version", file_path.string()
      );
      SPDLOG_ERROR(error_message);
      throw persistence::LoadDatabaseException(error_message);
   }
   return data_version.value();
}
}  // namespace

std::optional<Database> Database::loadDatabaseStateFromPath(
   const std::filesystem::path& save_directory
) {
   const RhyDBDirectory rhydb_directory{save_directory};
   auto rhydb_data_source = rhydb_directory.getMostRecentDataDirectory();
   if (rhydb_data_source.has_value()) {
      return loadDatabaseState(rhydb_data_source.value());
   }
   return std::nullopt;
}

Database Database::loadDatabaseState(const RhyDBDataSource& rhydb_data_source) {
   SPDLOG_INFO("Loading database from data source: {}", rhydb_data_source.toDebugString());
   const auto save_directory = rhydb_data_source.path;

   const auto database_schema_path = save_directory / DATABASE_SCHEMA_FILENAME;
   auto schema = schema::DatabaseSchema::loadFromFile(database_schema_path);

   Database database{schema};

   for (const auto& [table_name, _] : schema.tables) {
      SPDLOG_DEBUG("Loading data for table {}", table_name.getName());
      database.tables.at(table_name)
         ->loadData(save_directory / tableDataFilename(table_name.getName()));
   }

   database.data_version_ = loadDataVersion(save_directory / DATA_VERSION_FILENAME);

   SPDLOG_INFO(
      "Finished loading data_version from {}", (save_directory / DATA_VERSION_FILENAME).string()
   );

   SPDLOG_INFO("Database info after loading: {}", database.getDatabaseInfo());

   for (const auto& warning : query_engine::viewLoadWarnings(database.tables)) {
      SPDLOG_WARN("{}", warning);
   }

   return database;
}

DataVersion::Timestamp Database::getDataVersionTimestamp() const {
   return data_version_.timestamp;
}

void Database::updateDataVersion() {
   data_version_ = DataVersion::mineDataVersionAfter(data_version_);
   SPDLOG_DEBUG("Data version was set to {}", data_version_.toString());
}

namespace {

std::shared_ptr<arrow::Table> valueOrThrow(
   arrow::Result<std::shared_ptr<arrow::Table>> write_result
) {
   if (!write_result.ok()) {
      throw std::runtime_error(
         fmt::format("Failed to build the write result: {}", write_result.status().message())
      );
   }
   return std::move(write_result).ValueUnsafe();
}

}  // namespace

std::string Database::executeQueryAsArrowIpc(const std::string& query_string) {
   constexpr std::string_view REQUEST_ID = "executeQueryAsArrowIpc";
   const auto catalog = query_engine::Catalog::fromTables(tables);
   auto request = query_engine::command::parseRequest(
      query_string, query_engine::rhyql::QueryContext{.catalog = catalog}
   );

   std::ostringstream output_stream;
   auto make_output_sink = [&](const std::shared_ptr<arrow::Schema>& schema) {
      auto output_sink = query_engine::exec_node::ArrowIpcSink::make(&output_stream, schema);
      if (!output_sink.status().ok()) {
         throw std::runtime_error(
            fmt::format("Failed to create Arrow IPC writer: {}", output_sink.status().message())
         );
      }
      return std::move(output_sink).ValueUnsafe();
   };

   if (auto* command = std::get_if<query_engine::command::WriteCommandPtr>(&request)) {
      const auto write_result = valueOrThrow(
         (*command)->execute(*this, config::RuntimeConfig::withDefaults().query_options, REQUEST_ID)
      );
      auto output_sink = make_output_sink(write_result->schema());
      const auto status = query_engine::command::writeToSink(*write_result, output_sink);
      if (!status.ok()) {
         throw std::runtime_error(
            fmt::format("Failed to write the write result: {}", status.message())
         );
      }
      return output_stream.str();
   }

   auto query_plan = query_engine::Planner::planQuery(
      std::move(std::get<query_engine::operators::QueryNodePtr>(request)),
      tables,
      config::RuntimeConfig::withDefaults().query_options,
      REQUEST_ID
   );
   constexpr uint64_t DEFAULT_TIMEOUT_SECONDS = 120;
   auto output_sink = make_output_sink(query_plan.results_schema);
   query_plan.executeAndWrite(output_sink, DEFAULT_TIMEOUT_SECONDS);
   return output_stream.str();
}

std::shared_ptr<arrow::Table> Database::executeWrite(
   const std::string& query_string,
   const config::QueryOptions& query_options,
   std::string_view request_id
) {
   const auto catalog = query_engine::Catalog::fromTables(tables);
   const auto request = query_engine::command::parseRequest(
      query_string, query_engine::rhyql::QueryContext{.catalog = catalog}
   );
   const auto* command = std::get_if<query_engine::command::WriteCommandPtr>(&request);
   if (command == nullptr) {
      throw query_engine::IllegalQueryException(
         "expected a write statement, e.g. `<query>.insertInto(<table>)`"
      );
   }
   return valueOrThrow((*command)->execute(*this, query_options, request_id));
}

}  // namespace rhydb
