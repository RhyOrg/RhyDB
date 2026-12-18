#include "rhydb/query_engine/command/create_table_command.h"

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <ranges>
#include <set>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

#include <arrow/array/array_binary.h>
#include <arrow/array/util.h>
#include <arrow/compute/exec.h>
#include <arrow/scalar.h>
#include <fmt/ranges.h>

#include "rhydb/common/aa_symbols.h"
#include "rhydb/common/nucleotide_symbols.h"
#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/exec_node/arrow_batch_sink.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/query_plan.h"
#include "rhydb/query_engine/saneql/ast_to_query.h"
#include "rhydb/query_engine/saneql/function_registry.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/storage/column/column_metadata.h"
#include "rhydb/storage/column/sequence_column.h"
#include "rhydb/storage/column/string_column.h"
#include "rhydb/storage/column/zstd_compressed_string_column.h"
#include "rhydb/storage/table.h"

namespace rhydb::query_engine::command {

using saneql::FunctionSignature;
using saneql::ParameterDefinition;
using schema::DataType;
using storage::column::ColumnMetadata;
using storage::column::SequenceColumnMetadata;
using storage::column::StringColumn;
using storage::column::StringColumnMetadata;
using storage::column::ZstdCompressedStringColumnMetadata;

namespace {

const std::string GENERATE_INDEX_OPTION = "generateIndex";
const std::string REFERENCE_OPTION = "reference";
const std::string DICTIONARY_OPTION = "dictionary";

const FunctionSignature INDEXABLE_TYPE_SIGNATURE{
   {ParameterDefinition{.name = GENERATE_INDEX_OPTION, .required = false, .positional = false}},
};

const FunctionSignature SEQUENCE_TYPE_SIGNATURE{
   {ParameterDefinition{.name = REFERENCE_OPTION, .required = true, .positional = false}},
};

const FunctionSignature ZSTD_COMPRESSED_STRING_TYPE_SIGNATURE{
   {ParameterDefinition{.name = DICTIONARY_OPTION, .required = true, .positional = false}},
};

const FunctionSignature NO_OPTIONS_SIGNATURE{};

using saneql::ast::Expression;
using saneql::ast::extractBoolLiteral;
using saneql::ast::extractIdentifierName;
using saneql::ast::FunctionCall;
using saneql::ast::Identifier;
using saneql::ast::NamedArgument;
using saneql::ast::PositionalArgument;

// A type is written either as a bare name (`int`) or as a call with named options
// (`string(generateIndex := true)`).
ColumnDefinition parseColumnDefinition(
   const std::string& column_name,
   const Expression& type_expression,
   const saneql::QueryContext& context
) {
   static const std::vector<PositionalArgument> no_positional;
   static const std::vector<NamedArgument> no_named;

   std::string type_name;
   const std::vector<PositionalArgument>* positional = &no_positional;
   const std::vector<NamedArgument>* named = &no_named;
   if (const auto* identifier = std::get_if<Identifier>(&type_expression.value)) {
      type_name = identifier->name;
   } else if (const auto* call = std::get_if<FunctionCall>(&type_expression.value)) {
      type_name = call->function_name;
      positional = &call->positional_arguments;
      named = &call->named_arguments;
   } else {
      throw IllegalQueryException(
         "createTable(): the type of column '{}' must be a type name such as `int`, or a type "
         "with options such as `string(generateIndex := true)`, but got '{}'",
         column_name,
         type_expression.toString()
      );
   }

   const auto kind = schema::fromSchemaTypeName(type_name);
   CHECK_RHYDB_QUERY(
      kind != DataType::Kind::TIMESTAMP,
      "createTable(): column '{}' cannot have the type timestamp, as it is not supported as a "
      "column type",
      column_name
   );
   // Null for the parameterized sequence kinds, whose type is only known once their reference is
   // looked up
   const auto data_type =
      kind.has_value() ? schema::nonParameterizedDataType(*kind) : schema::DataTypePtr{};
   if (data_type != nullptr && DataType::canBeDictionaryEncoded(*data_type)) {
      auto options =
         saneql::bindArguments(type_name, INDEXABLE_TYPE_SIGNATURE, *positional, *named);
      const auto* generate_index = options.get(GENERATE_INDEX_OPTION);
      const bool is_indexed = generate_index != nullptr && extractBoolLiteral(*generate_index);
      const auto& type = is_indexed ? DataType::dictionaryEncoded(*data_type) : data_type;
      return ColumnDefinition{
         .name = column_name,
         .kind = type->getKind(),
         .type = type,
         .reference_name = std::nullopt,
         .dictionary_query = std::nullopt,
      };
   }

   if (data_type != nullptr && !schema::isSequenceColumn(data_type)) {
      std::ignore = saneql::bindArguments(type_name, NO_OPTIONS_SIGNATURE, *positional, *named);
      return ColumnDefinition{
         .name = column_name,
         .kind = data_type->getKind(),
         .type = data_type,
         .reference_name = std::nullopt,
         .dictionary_query = std::nullopt,
      };
   }

   if (kind.has_value() && schema::SequenceType::isSequenceKind(*kind)) {
      auto options = saneql::bindArguments(type_name, SEQUENCE_TYPE_SIGNATURE, *positional, *named);
      return ColumnDefinition{
         .name = column_name,
         .kind = *kind,
         .type = nullptr,
         .reference_name = extractIdentifierName(options.at(REFERENCE_OPTION)),
         .dictionary_query = std::nullopt,
      };
   }

   if (kind == DataType::Kind::ZSTD_COMPRESSED_STRING) {
      auto options = saneql::bindArguments(
         type_name, ZSTD_COMPRESSED_STRING_TYPE_SIGNATURE, *positional, *named
      );
      return ColumnDefinition{
         .name = column_name,
         .kind = DataType::Kind::ZSTD_COMPRESSED_STRING,
         .type = DataType::ZSTD_COMPRESSED_STRING,
         .reference_name = std::nullopt,
         .dictionary_query = saneql::convertExpression(options.at(DICTIONARY_OPTION), context),
      };
   }

   throw IllegalQueryException(
      "createTable(): unknown type '{}' of column '{}', expected one of string, int, int32, int64, "
      "float, boolean, date, binary, nucleotideSequence, aminoAcidSequence, zstdCompressedString",
      type_name,
      column_name
   );
}

/// Looks up the sequence of the `reference_genomes` row with the given name and type.
std::optional<std::string> findReferenceSequence(
   const storage::Table& reference_genomes,
   const std::string& name,
   std::string_view type
) {
   const auto& name_column = reference_genomes.getColumn<StringColumn>("name");
   const auto& type_column = reference_genomes.getColumn<StringColumn>("type");
   const auto& sequence_column = reference_genomes.getColumn<StringColumn>("sequence");
   for (const auto row_id : reference_genomes.row_layout) {
      if (
         name_column.isNull(row_id) || type_column.isNull(row_id) || sequence_column.isNull(row_id)
      ) {
         continue;
      }
      if (
         name_column.getValueString(row_id) == name && type_column.getValueString(row_id) == type
      ) {
         return sequence_column.getValueString(row_id);
      }
   }
   return std::nullopt;
}

std::string getReferenceSequence(
   const storage::Table& reference_genomes,
   const ColumnDefinition& column,
   std::string_view type
) {
   const auto& reference_name = column.reference_name.value();
   auto sequence = findReferenceSequence(reference_genomes, reference_name, type);
   CHECK_RHYDB_QUERY(
      sequence.has_value(),
      "createTable(): column '{}' requires a reference named '{}' of type '{}', but the table '{}' "
      "does not contain one",
      column.name,
      reference_name,
      type,
      schema::REFERENCE_GENOMES_TABLE_NAME
   );
   return std::move(sequence).value();
}

template <typename SymbolType>
std::vector<typename SymbolType::Symbol> toReferenceSymbols(
   const std::string& sequence,
   const ColumnDefinition& column
) {
   CHECK_RHYDB_QUERY(
      !sequence.empty(),
      "createTable(): the reference '{}' of column '{}' must not be empty",
      column.reference_name.value(),
      column.name
   );
   std::vector<typename SymbolType::Symbol> symbols;
   symbols.reserve(sequence.size());
   for (const char character : sequence) {
      auto symbol = SymbolType::charToSymbol(character);
      CHECK_RHYDB_QUERY(
         symbol.has_value(),
         "createTable(): the reference '{}' of column '{}' contains the illegal {} symbol '{}'",
         column.reference_name.value(),
         column.name,
         SymbolType::SYMBOL_NAME_LOWER_CASE,
         character
      );
      symbols.push_back(*symbol);
   }
   return symbols;
}

/// Collects the values of a result with a single `string` column.
class StringValuesSink : public exec_node::ArrowBatchSink {
  public:
   std::vector<std::optional<std::string>> values;

   arrow::Status writeBatch(const arrow::compute::ExecBatch& batch) override {
      RHYDB_ASSERT_EQ(batch.values.size(), static_cast<size_t>(1));
      const auto& datum = batch.values.front();
      std::shared_ptr<arrow::Array> array;
      if (datum.is_array()) {
         array = datum.make_array();
      } else {
         ARROW_ASSIGN_OR_RAISE(array, arrow::MakeArrayFromScalar(*datum.scalar(), batch.length));
      }
      const auto& string_array = dynamic_cast<const arrow::LargeStringArray&>(*array);
      for (int64_t row = 0; row < string_array.length(); ++row) {
         if (string_array.IsNull(row)) {
            values.emplace_back(std::nullopt);
         } else {
            values.emplace_back(std::string{string_array.GetView(row)});
         }
      }
      return arrow::Status::OK();
   }

   arrow::Status finish() override { return arrow::Status::OK(); }
};

/// Runs the `dictionary` query of a `zstdCompressedString` column, which must produce exactly one
/// row with exactly one non-null `string` column.
std::string computeDictionary(
   const std::string& column_name,
   operators::QueryNodePtr dictionary_query,
   const Database& database,
   const config::QueryOptions& query_options,
   std::string_view request_id
) {
   const auto output_schema = dictionary_query->getOutputSchema();
   CHECK_RHYDB_QUERY(
      output_schema.size() == 1 && output_schema.front().type->getPlainType() == DataType::STRING,
      "createTable(): the dictionary of column '{}' must be a query with exactly one column of "
      "type "
      "`string`, e.g. `reference_genomes.filter(name = 'main' && type = 'nucleotide')"
      ".project({{sequence}})`, but it has the columns [{}]",
      column_name,
      fmt::join(
         output_schema | std::views::transform([](const auto& column) {
            return fmt::format("{}: {}", column.name, schema::dataTypeToString(column.type));
         }),
         ", "
      )
   );

   auto query_plan =
      Planner::planQuery(std::move(dictionary_query), database.tables, query_options, request_id);
   StringValuesSink sink;
   constexpr uint64_t DEFAULT_TIMEOUT_SECONDS = 120;
   query_plan.executeAndWrite(sink, DEFAULT_TIMEOUT_SECONDS);

   CHECK_RHYDB_QUERY(
      sink.values.size() == 1,
      "createTable(): the dictionary query of column '{}' must produce exactly one row, but "
      "produced {}",
      column_name,
      sink.values.size()
   );
   CHECK_RHYDB_QUERY(
      sink.values.front().has_value(),
      "createTable(): the dictionary query of column '{}' produced null",
      column_name
   );
   return std::move(sink.values.front()).value();
}

/// The metadata of the new column `column`. Sets the `type` of an aligned sequence column, which
/// has the length of its reference sequence.
std::shared_ptr<ColumnMetadata> createColumnMetadata(
   ColumnDefinition& column,
   const storage::Table& reference_genomes,
   const Database& database,
   const config::QueryOptions& query_options,
   std::string_view request_id
) {
   using Kind = DataType::Kind;
   switch (column.kind) {
      case Kind::STRING:
         return std::make_shared<StringColumnMetadata>(column.name);
      case Kind::DICTIONARY_ENCODED:
      case Kind::DATE32:
      case Kind::BOOL:
      case Kind::INT32:
      case Kind::INT64:
      case Kind::FLOAT:
      case Kind::BINARY:
         return std::make_shared<ColumnMetadata>(column.name);
      case Kind::TIMESTAMP:
         RHYDB_UNREACHABLE();
      case Kind::NUCLEOTIDE_SEQUENCE: {
         auto reference = getReferenceSequence(
            reference_genomes, column, schema::REFERENCE_GENOMES_NUCLEOTIDE_TYPE
         );
         auto symbols = toReferenceSymbols<Nucleotide>(reference, column);
         column.type = DataType::nucleotideSequence(static_cast<uint32_t>(symbols.size()));
         return std::make_shared<SequenceColumnMetadata<Nucleotide>>(
            column.name, std::move(symbols)
         );
      }
      case Kind::AMINO_ACID_SEQUENCE: {
         auto reference = getReferenceSequence(
            reference_genomes, column, schema::REFERENCE_GENOMES_AMINO_ACID_TYPE
         );
         auto symbols = toReferenceSymbols<AminoAcid>(reference, column);
         column.type = DataType::aminoAcidSequence(static_cast<uint32_t>(symbols.size()));
         return std::make_shared<SequenceColumnMetadata<AminoAcid>>(
            column.name, std::move(symbols)
         );
      }
      case Kind::ZSTD_COMPRESSED_STRING: {
         auto dictionary = computeDictionary(
            column.name,
            std::move(column.dictionary_query).value(),
            database,
            query_options,
            request_id
         );
         return std::make_shared<ZstdCompressedStringColumnMetadata>(
            column.name, std::move(dictionary)
         );
      }
   }
   RHYDB_UNREACHABLE();
}

using saneql::ast::RecordLiteral;

std::vector<ColumnDefinition> parseColumnDefinitions(
   const Expression& columns,
   const saneql::QueryContext& context
) {
   const auto* record = std::get_if<RecordLiteral>(&columns.value);
   CHECK_RHYDB_QUERY(
      record != nullptr && !record->fields.empty(),
      "createTable(): the columns must be a non-empty record of column types, e.g. "
      "`{{key := string, age := int}}`, but got '{}'",
      columns.toString()
   );

   std::vector<ColumnDefinition> result;
   std::set<std::string> seen_names;
   for (const auto& field : record->fields) {
      CHECK_RHYDB_QUERY(
         seen_names.insert(field.name).second,
         "createTable(): the column '{}' is defined more than once",
         field.name
      );
      result.push_back(parseColumnDefinition(field.name, *field.value, context));
   }
   return result;
}

/// The primary key must name a column of type `string` without `generateIndex`.
void checkPrimaryKey(
   const std::vector<ColumnDefinition>& columns,
   const std::optional<std::string>& primary_key
) {
   if (!primary_key.has_value()) {
      return;
   }
   auto primary_key_column = std::ranges::find_if(columns, [&](const auto& column) {
      return column.name == *primary_key;
   });
   CHECK_RHYDB_QUERY(
      primary_key_column != columns.end(),
      "createTable(): the primary key '{}' is not one of the table's columns",
      *primary_key
   );
   CHECK_RHYDB_QUERY(
      primary_key_column->type == DataType::STRING,
      "createTable(): the primary key '{}' must be a column of type `string` without "
      "`generateIndex`",
      *primary_key
   );
}

}  // namespace

WriteCommandPtr buildCreateTable(
   const saneql::BoundArguments& args,
   const saneql::QueryContext& context,
   std::string_view /*statement*/
) {
   auto table_name = extractIdentifierName(args.at("table"));
   auto columns = parseColumnDefinitions(args.at("columns"), context);
   std::optional<std::string> primary_key;
   if (const auto* primary_key_expr = args.get("primaryKey")) {
      primary_key = extractIdentifierName(*primary_key_expr);
   }
   return std::make_unique<CreateTableCommand>(
      schema::TableName{std::move(table_name)}, std::move(columns), std::move(primary_key)
   );
}

CreateTableCommand::CreateTableCommand(
   schema::TableName table_name,
   std::vector<ColumnDefinition> columns,
   std::optional<std::string> primary_key
)
    : table_name_(std::move(table_name)),
      columns_(std::move(columns)),
      primary_key_(std::move(primary_key)) {}

arrow::Result<std::shared_ptr<arrow::Table>> CreateTableCommand::execute(
   Database& database,
   const config::QueryOptions& query_options,
   std::string_view request_id
) {
   const auto valid_table_name = Database::validateTableName(table_name_.getName());
   CHECK_RHYDB_QUERY(valid_table_name.has_value(), "createTable(): {}", valid_table_name.error());
   if (const auto existing = Catalog::fromTables(database.tables).find(table_name_.getName())) {
      CHECK_RHYDB_QUERY(
         !std::holds_alternative<ViewDefinition>(*existing),
         "createTable(): a view named '{}' already exists",
         table_name_.getName()
      );
      throw IllegalQueryException(
         "createTable(): a table named '{}' already exists", table_name_.getName()
      );
   }
   checkPrimaryKey(columns_, primary_key_);

   const auto& reference_genomes =
      *database.tables.at(schema::TableName{std::string{schema::REFERENCE_GENOMES_TABLE_NAME}});
   std::map<schema::ColumnIdentifier, std::shared_ptr<ColumnMetadata>> column_metadata;
   for (auto& column : columns_) {
      auto metadata =
         createColumnMetadata(column, reference_genomes, database, query_options, request_id);
      column_metadata.emplace(
         schema::ColumnIdentifier{.name = column.name, .type = column.type}, std::move(metadata)
      );
   }

   auto primary_key = primary_key_.transform([](const std::string& name) {
      return schema::ColumnIdentifier{.name = name, .type = DataType::STRING};
   });
   database.createTable(
      table_name_,
      std::make_shared<schema::TableSchema>(std::move(column_metadata), std::move(primary_key))
   );
   database.updateDataVersion();

   return makeWriteSummary(
      "createdTable", std::make_shared<arrow::LargeStringScalar>(table_name_.getName())
   );
}

}  // namespace rhydb::query_engine::command
