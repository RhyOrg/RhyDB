#include "lapis/lapis_output.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <string_view>
#include <utility>

#include <Poco/DeflatingStream.h>
#include <Poco/URI.h>
#include <arrow/api.h>
#include <zstd.h>

#include <rhydb/common/base64.h>
#include <rhydb/common/date32.h>

namespace rhydb_app::lapis {

using Json = nlohmann::ordered_json;

namespace {

const std::vector<std::string> MUTATION_COLUMNS = {
   "mutation",
   "count",
   "coverage",
   "proportion",
   "sequenceName",
   "mutationFrom",
   "mutationTo",
   "position",
};
const std::vector<std::string> INSERTION_COLUMNS =
   {"insertion", "count", "insertedSymbols", "position", "sequenceName"};
const std::string REPORT_TO =
   "Please report to https://github.com/GenSpectrum/LAPIS/issues in case you encounter any "
   "unexpected issues. Please include the request ID and the requestInfo in your report.";

bool contains(const std::vector<std::string>& items, const std::string& item) {
   return std::ranges::find(items, item) != items.end();
}

std::string text(const Json& value) {
   return value.is_string() ? value.get<std::string>() : value.dump();
}

Json mutationRecord(const LapisRequest& request, const LapisSchema& schema, Json row) {
   const bool nucleotide = request.endpoint == Endpoint::NUCLEOTIDE_MUTATIONS;
   auto requested = [&](const std::string& field) {
      return request.fields.empty() || contains(request.fields, field);
   };
   Json out;
   if (requested("mutation")) {
      auto core = text(row["mutationFrom"]) + text(row["position"]) + text(row["mutationTo"]);
      const bool prefix = !nucleotide || !schema.isSingleSegmented();
      out["mutation"] = prefix ? text(row["sequenceName"]) + ":" + core : core;
   }
   for (const auto* field : {"count", "coverage", "proportion"}) {
      if (row.contains(field) && !row[field].is_null()) {
         out[field] = row[field];
      }
   }
   if (requested("sequenceName")) {
      out["sequenceName"] = nucleotide && schema.isSingleSegmented() ? Json() : row["sequenceName"];
   }
   for (const auto* field : {"mutationFrom", "mutationTo", "position"}) {
      if (requested(field)) {
         out[field] = row[field];
      }
   }
   return out;
}

Json insertionRecord(const LapisRequest& request, const LapisSchema& schema, Json row) {
   const bool null_sequence_name =
      request.endpoint == Endpoint::NUCLEOTIDE_INSERTIONS && schema.isSingleSegmented();
   const Json sequence_name = null_sequence_name ? Json() : row["sequenceName"];
   const auto prefix = sequence_name.is_null() ? "" : text(sequence_name) + ":";
   Json out;
   out["insertion"] = "ins_" + prefix + text(row["position"]) + ":" + text(row["insertedSymbols"]);
   out["count"] = row["count"];
   out["insertedSymbols"] = row["insertedSymbols"];
   out["position"] = row["position"];
   out["sequenceName"] = sequence_name;
   return out;
}

/// The columns of CSV/TSV output, in LAPIS' order.
std::vector<std::string> tableColumns(const LapisRequest& request, const LapisSchema& schema) {
   std::vector<std::string> columns;
   switch (request.endpoint) {
      case Endpoint::NUCLEOTIDE_MUTATIONS:
      case Endpoint::AMINO_ACID_MUTATIONS:
         for (const auto& column : MUTATION_COLUMNS) {
            if (request.fields.empty() || contains(request.fields, column)) {
               columns.push_back(column);
            }
         }
         break;
      case Endpoint::NUCLEOTIDE_INSERTIONS:
      case Endpoint::AMINO_ACID_INSERTIONS:
         columns = INSERTION_COLUMNS;
         break;
      case Endpoint::AGGREGATED:
         columns = request.fields;
         columns.emplace_back("count");
         break;
      case Endpoint::DETAILS:
         columns = request.fields;
         if (columns.empty()) {
            for (const auto& field : schema.metadata) {
               columns.push_back(field.name);
            }
         }
         break;
      default:
         break;
   }
   return columns;
}

/// A set of characters, to find any of them in a field with one table lookup per character.
class CharacterSet {
   std::array<bool, 256> members{};

  public:
   CharacterSet(std::initializer_list<char> characters) {
      for (const char character : characters) {
         members.at(static_cast<unsigned char>(character)) = true;
      }
   }

   [[nodiscard]] bool foundIn(std::string_view text) const {
      return std::ranges::any_of(text, [this](char character) {
         return members[static_cast<unsigned char>(character)];
      });
   }
};

const CharacterSet CSV_QUOTED = {'\n', '\r', '"', ','};
const CharacterSet TSV_QUOTED = {'\n', '\r', '"', '\t'};
const CharacterSet TSV_ESCAPED = {'\n', '\t'};

/// commons-csv QuoteMode.MINIMAL as used by CSVFormat.DEFAULT.
void appendField(
   std::string& out,
   std::string_view field,
   char delimiter,
   bool first_in_record,
   bool escaped
) {
   if (escaped) {
      if (!TSV_ESCAPED.foundIn(field)) {
         out += field;
         return;
      }
      for (const char character : field) {
         if (character == '\n') {
            out += "\\n";
         } else if (character == '\t') {
            out += "\\t";
         } else {
            out += character;
         }
      }
      return;
   }
   bool quote = false;
   if (field.empty()) {
      quote = first_in_record;
   } else if (
      static_cast<unsigned char>(field.front()) <= '#' ||
      static_cast<unsigned char>(field.back()) <= ' '
   ) {
      quote = true;
   } else {
      quote = (delimiter == '\t' ? TSV_QUOTED : CSV_QUOTED).foundIn(field);
   }
   if (!quote) {
      out += field;
      return;
   }
   out += '"';
   for (const char character : field) {
      if (character == '"') {
         out += '"';
      }
      out += character;
   }
   out += '"';
}

/// `YYYY-MM-DD` as rhydb::common::date32ToString writes it, without its formatting overhead for
/// years 0 to 9999 (days-to-civil conversion from
/// https://howardhinnant.github.io/date_algorithms.html).
void writeDate(int32_t days_since_epoch, std::string& out) {
   const int64_t shifted_days = int64_t{days_since_epoch} + 719468;
   const int64_t era = (shifted_days >= 0 ? shifted_days : shifted_days - 146096) / 146097;
   const int64_t day_of_era = shifted_days - (era * 146097);
   const int64_t year_of_era =
      (day_of_era - (day_of_era / 1460) + (day_of_era / 36524) - (day_of_era / 146096)) / 365;
   const int64_t day_of_year =
      day_of_era - ((365 * year_of_era) + (year_of_era / 4) - (year_of_era / 100));
   const int64_t shifted_month = ((5 * day_of_year) + 2) / 153;
   const int64_t day = day_of_year - (((153 * shifted_month) + 2) / 5) + 1;
   const int64_t month = shifted_month < 10 ? shifted_month + 3 : shifted_month - 9;
   const int64_t year = year_of_era + (era * 400) + (month <= 2 ? 1 : 0);
   if (year < 0 || year > 9999) {
      out = rhydb::common::date32ToString(days_since_epoch);
      return;
   }
   out.resize(10);
   auto digits = [&](size_t position, int64_t value, int count) {
      for (int i = count - 1; i >= 0; --i) {
         out[position + static_cast<size_t>(i)] = static_cast<char>('0' + (value % 10));
         value /= 10;
      }
   };
   digits(0, year, 4);
   out[4] = '-';
   digits(5, month, 2);
   out[7] = '-';
   digits(8, day, 2);
}

/// Null is printed unquoted as "".
void appendField(
   std::string& out,
   const Json& value,
   char delimiter,
   bool first_in_record,
   bool escaped
) {
   if (!value.is_null()) {
      appendField(out, std::string_view{text(value)}, delimiter, first_in_record, escaped);
   }
}

/// The value types NdjsonSink writes, which are the ones RhyDB results have.
bool isSupported(arrow::Type::type type) {
   using arrow::Type;
   switch (type) {
      case Type::INT32:
      case Type::INT64:
      case Type::DOUBLE:
      case Type::FLOAT:
      case Type::DATE32:
      case Type::LARGE_STRING:
      case Type::LARGE_BINARY:
      case Type::BOOL:
         return true;
      default:
         return false;
   }
}

/// A column of a result batch, as read by `writeBatch`.
struct BatchColumn {
   std::shared_ptr<arrow::Array> array;
   arrow::Type::type type = array->type_id();

   [[nodiscard]] bool isNull(int64_t row) const {
      return array->IsNull(row) || (isFloat() && !std::isfinite(floatValue(row)));
   }

   [[nodiscard]] bool isFloat() const {
      return type == arrow::Type::DOUBLE || type == arrow::Type::FLOAT;
   }

   [[nodiscard]] double floatValue(int64_t row) const {
      return type == arrow::Type::DOUBLE ? static_cast<const arrow::DoubleArray&>(*array).Value(row)
                                         : static_cast<const arrow::FloatArray&>(*array).Value(row);
   }

   /// Strings, dates and binary values are JSON strings, the others are JSON literals.
   [[nodiscard]] bool isString() const {
      return type == arrow::Type::LARGE_STRING || type == arrow::Type::DATE32 ||
             type == arrow::Type::LARGE_BINARY;
   }

   /// The value of a non-null row as `text(Json)` gives it for the parsed NDJSON value: strings
   /// unquoted, numbers and booleans as JSON. Points into the array or into `scratch`.
   [[nodiscard]] std::string_view text(int64_t row, std::string& scratch) const {
      switch (type) {
         case arrow::Type::LARGE_STRING:
            return static_cast<const arrow::LargeStringArray&>(*array).GetView(row);
         case arrow::Type::INT32:
         case arrow::Type::INT64: {
            const int64_t value = type == arrow::Type::INT32
                                     ? static_cast<const arrow::Int32Array&>(*array).Value(row)
                                     : static_cast<const arrow::Int64Array&>(*array).Value(row);
            scratch.resize(24);
            const auto result =
               std::to_chars(scratch.data(), scratch.data() + scratch.size(), value);
            scratch.resize(static_cast<size_t>(result.ptr - scratch.data()));
            return scratch;
         }
         case arrow::Type::DOUBLE:
         case arrow::Type::FLOAT:
            scratch = Json(floatValue(row)).dump();
            return scratch;
         case arrow::Type::DATE32:
            writeDate(static_cast<const arrow::Date32Array&>(*array).Value(row), scratch);
            return scratch;
         case arrow::Type::LARGE_BINARY:
            scratch = rhydb::encodeBase64(
               static_cast<const arrow::LargeBinaryArray&>(*array).GetView(row)
            );
            return scratch;
         case arrow::Type::BOOL:
            return static_cast<const arrow::BooleanArray&>(*array).Value(row) ? "true" : "false";
         default:
            return {};
      }
   }

   /// The value as JSON, as NdjsonSink writes it and nlohmann's dump of the parsed value repeats.
   void appendJson(std::string& out, int64_t row, std::string& scratch) const {
      if (isNull(row)) {
         out += "null";
         return;
      }
      const auto value = text(row, scratch);
      if (!isString()) {
         out += value;
         return;
      }
      const bool plain = std::ranges::all_of(value, [](char character) {
         const auto byte = static_cast<unsigned char>(character);
         return byte >= 0x20 && byte < 0x7f && byte != '"' && byte != '\\';
      });
      if (plain) {
         out += '"';
         out += value;
         out += '"';
      } else {
         out += Json(value).dump();
      }
   }

   [[nodiscard]] Json json(int64_t row, std::string& scratch) const {
      if (isNull(row)) {
         return nullptr;
      }
      switch (type) {
         case arrow::Type::INT32:
         case arrow::Type::INT64:
            return Json::parse(text(row, scratch));
         case arrow::Type::DOUBLE:
         case arrow::Type::FLOAT:
            return floatValue(row);
         case arrow::Type::BOOL:
            return static_cast<const arrow::BooleanArray&>(*array).Value(row);
         default:
            return text(row, scratch);
      }
   }
};

arrow::Result<std::vector<BatchColumn>> batchColumns(
   const arrow::compute::ExecBatch& batch,
   const arrow::Schema& schema
) {
   std::vector<BatchColumn> result;
   for (int i = 0; i < schema.num_fields(); ++i) {
      if (!isSupported(schema.field(i)->type()->id())) {
         return arrow::Status::NotImplemented(
            "LAPIS output of ", schema.field(i)->type()->ToString(), " values"
         );
      }
      const auto& datum = batch.values.at(static_cast<size_t>(i));
      if (datum.is_array()) {
         result.push_back({.array = datum.make_array()});
      } else {
         ARROW_ASSIGN_OR_RAISE(
            auto array, arrow::MakeArrayFromScalar(*datum.scalar(), batch.length)
         );
         result.push_back({.array = std::move(array)});
      }
   }
   return result;
}

/// Index of the column named `name` in `schema`, or -1.
int columnIndex(const arrow::Schema& schema, const std::string& name) {
   for (int i = 0; i < schema.num_fields(); ++i) {
      if (schema.field(i)->name() == name) {
         return i;
      }
   }
   return -1;
}

std::string lower(std::string text) {
   std::ranges::transform(text, text.begin(), [](unsigned char character) {
      return std::tolower(character);
   });
   return text;
}

/// Output is collected per batch and handed to the stream in blocks of this size.
const size_t WRITE_BLOCK_SIZE = size_t{256} * 1024;

const int ZSTD_LEVEL = 3;

std::string zstd(const std::string& input) {
   std::string output(ZSTD_compressBound(input.size()), '\0');
   const size_t size =
      ZSTD_compress(output.data(), output.size(), input.data(), input.size(), ZSTD_LEVEL);
   if (ZSTD_isError(size) != 0) {
      throw std::runtime_error(ZSTD_getErrorName(size));
   }
   output.resize(size);
   return output;
}

}  // namespace

using Kind = OutputFormat::Kind;

std::string infoJson(const ResponseInfo& info) {
   Json json;
   json["dataVersion"] = info.data_version ? Json(*info.data_version) : Json();
   json["requestId"] = info.request_id;
   json["requestInfo"] = info.request_info;
   json["reportTo"] = REPORT_TO;
   json["lapisVersion"] = "rhydb-lapis-shim";
   json["rhydbVersion"] = info.rhydb_version;
   return json.dump();
}

OutputFormat chooseOutput(const LapisRequest& request, const std::string& accept) {
   if (isSequencesEndpoint(request.endpoint)) {
      switch (request.sequences_format) {
         case SequencesFormat::FASTA:
            return {
               .kind = Kind::FASTA,
               .content_type = "text/x-fasta;charset=UTF-8",
               .extension = "fasta",
            };
         case SequencesFormat::JSON:
            return {
               .kind = Kind::SEQUENCES_JSON,
               .content_type = "application/json",
               .extension = "json",
            };
         case SequencesFormat::NDJSON:
            return {
               .kind = Kind::SEQUENCES_NDJSON,
               .content_type = "application/x-ndjson",
               .extension = "ndjson",
            };
      }
   }
   const auto& data_format = request.data_format;
   OutputFormat format{.kind = Kind::DELIMITED};
   if (data_format == "csv" || data_format == "csv-without-headers") {
      format.headers = data_format == "csv";
   } else if (data_format == "tsv" || data_format == "tsv-escaped") {
      format.delimiter = '\t';
      format.escaped = data_format == "tsv-escaped";
   } else if (!data_format.empty() && data_format != "json") {
      throw LapisNotAcceptable("Unsupported dataFormat: " + data_format);
   } else if (data_format.empty() && accept.contains("text/csv")) {
      format.headers = !accept.contains("headers=false");
   } else if (data_format.empty() && accept.contains("text/tab-separated-values")) {
      format.delimiter = '\t';
      format.headers = !accept.contains("headers=false");
   } else {
      format.kind = request.download_as_file ? Kind::JSON_ARRAY : Kind::TABLE_JSON;
      format.content_type = "application/json";
      format.extension = "json";
      return format;
   }
   const bool csv = format.delimiter == ',';
   if (!format.headers) {
      format.content_type = "text/plain;charset=UTF-8";
   } else {
      format.content_type =
         csv ? "text/csv;charset=UTF-8" : "text/tab-separated-values;charset=UTF-8";
   }
   format.extension = csv ? "csv" : "tsv";
   return format;
}

Encoding setBodyHeaders(
   const Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const OutputFormat& format
) {
   response.setContentType(format.content_type);
   const auto& compression = lapis_request.compression;
   if (lapis_request.download_as_file) {
      auto name = lapis_request.download_file_basename.empty()
                     ? std::string{endpointName(lapis_request.endpoint)}
                     : lapis_request.download_file_basename;
      name += "." + format.extension;
      if (!compression.empty()) {
         name += compression == "gzip" ? ".gz" : ".zst";
      }
      response.set(
         "Content-Disposition", "attachment; filename=" + name + "; filename*=UTF-8''" + name
      );
   }
   if (!compression.empty()) {
      response.setContentType(compression == "gzip" ? "application/gzip" : "application/zstd");
      return compression == "gzip" ? Encoding::GZIP : Encoding::ZSTD;
   }
   if (!lapis_request.download_as_file && request.has("Accept-Encoding")) {
      const auto accepted = request.get("Accept-Encoding");
      if (accepted.contains("zstd")) {
         response.set("Content-Encoding", "zstd");
         return Encoding::ZSTD;
      }
      if (accepted.contains("gzip")) {
         response.set("Content-Encoding", "gzip");
         return Encoding::GZIP;
      }
   }
   return Encoding::NONE;
}

LapisWriter::LapisWriter(
   const LapisRequest& request,
   const LapisSchema& schema,
   OutputFormat format,
   std::ostream& out
)
    : request(request),
      schema(schema),
      format(std::move(format)),
      out(out) {
   switch (this->format.kind) {
      case Kind::TABLE_JSON:
         out << R"({"data":[)";
         break;
      case Kind::JSON_ARRAY:
      case Kind::SEQUENCES_JSON:
         out << '[';
         break;
      case Kind::DELIMITED:
         columns = tableColumns(request, schema);
         if (this->format.headers) {
            writeRecord(std::vector<Json>(columns.begin(), columns.end()));
         }
         break;
      case Kind::FASTA:
      case Kind::SEQUENCES_NDJSON:
         break;
   }
}

Json LapisWriter::lapisRecord(Json row) const {
   switch (request.endpoint) {
      case Endpoint::NUCLEOTIDE_MUTATIONS:
      case Endpoint::AMINO_ACID_MUTATIONS:
         return mutationRecord(request, schema, std::move(row));
      case Endpoint::NUCLEOTIDE_INSERTIONS:
      case Endpoint::AMINO_ACID_INSERTIONS:
         return insertionRecord(request, schema, std::move(row));
      default:
         return row;
   }
}

void LapisWriter::writeRecord(const std::vector<Json>& values) {
   line.clear();
   for (size_t i = 0; i < values.size(); ++i) {
      if (i > 0) {
         line += format.delimiter;
      }
      appendField(line, values[i], format.delimiter, i == 0, format.escaped);
   }
   line += '\n';
   out << line;
}

void LapisWriter::writeRow(Json row) {
   const bool first = std::exchange(first_row, false);
   switch (format.kind) {
      case Kind::TABLE_JSON:
      case Kind::JSON_ARRAY:
         if (!first) {
            out << ',';
         }
         out << lapisRecord(std::move(row)).dump();
         break;
      case Kind::DELIMITED: {
         const auto record = lapisRecord(std::move(row));
         std::vector<Json> values;
         values.reserve(columns.size());
         for (const auto& column : columns) {
            values.push_back(record.contains(column) ? record.at(column) : Json());
         }
         writeRecord(values);
         break;
      }
      case Kind::FASTA:
      case Kind::SEQUENCES_JSON:
      case Kind::SEQUENCES_NDJSON:
         throw std::logic_error("Sequences are written by writeBatch");
   }
}

namespace {

/// What writeBatch produces: appended to `buffer`, which goes to `out` in blocks.
struct BlockSink {
   std::string& buffer;
   std::ostream& out;

   void write(bool all) {
      if (all || buffer.size() >= WRITE_BLOCK_SIZE) {
         out.write(buffer.data(), static_cast<std::streamsize>(buffer.size()));
         buffer.clear();
      }
   }
};

/// The rows of a batch, prepared once per batch.
struct BatchRows {
   const std::vector<BatchColumn>& values;
   const arrow::Schema& columns;
   int64_t count;
};

void writeDelimitedRows(
   const BatchRows& rows,
   const std::vector<std::string>& table_columns,
   const OutputFormat& format,
   BlockSink& sink
) {
   std::string scratch;
   std::vector<int> indices;
   indices.reserve(table_columns.size());
   for (const auto& column : table_columns) {
      indices.push_back(columnIndex(rows.columns, column));
   }
   for (int64_t row = 0; row < rows.count; ++row) {
      for (size_t i = 0; i < indices.size(); ++i) {
         if (i > 0) {
            sink.buffer += format.delimiter;
         }
         if (indices[i] < 0 || rows.values[static_cast<size_t>(indices[i])].isNull(row)) {
            continue;
         }
         const auto& value = rows.values[static_cast<size_t>(indices[i])];
         appendField(
            sink.buffer, value.text(row, scratch), format.delimiter, i == 0, format.escaped
         );
      }
      sink.buffer += '\n';
      sink.write(false);
   }
}

/// `"key":` per column, with the separating comma; `unaligned_` stripped if `strip`.
std::vector<std::string> jsonKeys(const arrow::Schema& columns, bool strip) {
   const std::string prefix = "unaligned_";
   std::vector<std::string> keys;
   keys.reserve(static_cast<size_t>(columns.num_fields()));
   for (int i = 0; i < columns.num_fields(); ++i) {
      const auto& name = columns.field(i)->name();
      const auto key = strip && name.starts_with(prefix) ? name.substr(prefix.size()) : name;
      keys.push_back((i > 0 ? "," : "") + Json(key).dump() + ":");
   }
   return keys;
}

void writeJsonRows(
   const BatchRows& rows,
   const LapisRequest& request,
   const OutputFormat& format,
   bool& first_row,
   BlockSink& sink
) {
   const bool sequences =
      format.kind == Kind::SEQUENCES_JSON || format.kind == Kind::SEQUENCES_NDJSON;
   const auto keys = jsonKeys(
      rows.columns, sequences && request.endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES
   );
   const bool ndjson = format.kind == Kind::SEQUENCES_NDJSON;
   std::string scratch;
   for (int64_t row = 0; row < rows.count; ++row) {
      if (!ndjson && !std::exchange(first_row, false)) {
         sink.buffer += ',';
      }
      sink.buffer += '{';
      for (size_t i = 0; i < rows.values.size(); ++i) {
         sink.buffer += keys[i];
         rows.values[i].appendJson(sink.buffer, row, scratch);
      }
      sink.buffer += '}';
      if (ndjson) {
         sink.buffer += '\n';
      }
      sink.write(false);
   }
}

const int SEQUENCE_NAME_SOURCE = -2;
const int NO_SOURCE = -1;

/// Per placeholder: the column it names (first case-insensitive match), NO_SOURCE for none, or
/// SEQUENCE_NAME_SOURCE for the sequence name.
std::vector<int> placeholderSources(
   const std::vector<Placeholder>& placeholders,
   const arrow::Schema& columns
) {
   std::vector<int> sources;
   sources.reserve(placeholders.size());
   for (const auto& placeholder : placeholders) {
      const auto name = lower(placeholder.name);
      int source = name == ".segment" || name == ".gene" ? SEQUENCE_NAME_SOURCE : NO_SOURCE;
      for (int i = 0; source == NO_SOURCE && i < columns.num_fields(); ++i) {
         if (lower(columns.field(i)->name()) == name) {
            source = i;
         }
      }
      sources.push_back(source);
   }
   return sources;
}

void writeFastaRows(const BatchRows& rows, const LapisRequest& request, BlockSink& sink) {
   const auto placeholders = fastaPlaceholders(request.fasta_header_template);
   const auto sources = placeholderSources(placeholders, rows.columns);
   std::vector<int> sequence_columns;
   sequence_columns.reserve(request.sequence_names.size());
   for (const auto& name : request.sequence_names) {
      sequence_columns.push_back(columnIndex(rows.columns, sequenceColumn(request.endpoint, name)));
   }
   const auto& header_template = request.fasta_header_template;
   std::string scratch;
   auto write_header = [&](int64_t row, const std::string& sequence_name) {
      sink.buffer += '>';
      size_t last = 0;
      for (size_t i = 0; i < placeholders.size(); ++i) {
         sink.buffer.append(header_template, last, placeholders[i].offset - last);
         last = placeholders[i].offset + placeholders[i].length;
         if (sources[i] == SEQUENCE_NAME_SOURCE) {
            sink.buffer += sequence_name;
         } else if (sources[i] >= 0 && !rows.values[static_cast<size_t>(sources[i])].isNull(row)) {
            sink.buffer += rows.values[static_cast<size_t>(sources[i])].text(row, scratch);
         }
      }
      sink.buffer.append(header_template, last);
      sink.buffer += '\n';
   };
   for (int64_t row = 0; row < rows.count; ++row) {
      for (size_t sequence = 0; sequence < sequence_columns.size(); ++sequence) {
         const int column = sequence_columns[sequence];
         if (column < 0 || rows.values[static_cast<size_t>(column)].isNull(row)) {
            continue;
         }
         write_header(row, request.sequence_names[sequence]);
         sink.buffer += rows.values[static_cast<size_t>(column)].text(row, scratch);
         sink.buffer += '\n';
         sink.write(false);
      }
   }
}

}  // namespace

arrow::Status LapisWriter::writeBatch(
   const arrow::compute::ExecBatch& batch,
   const arrow::Schema& columns
) {
   ARROW_ASSIGN_OR_RAISE(const auto values, batchColumns(batch, columns));
   const BatchRows rows{.values = values, .columns = columns, .count = batch.length};
   const bool assembled = request.endpoint == Endpoint::NUCLEOTIDE_MUTATIONS ||
                          request.endpoint == Endpoint::AMINO_ACID_MUTATIONS ||
                          request.endpoint == Endpoint::NUCLEOTIDE_INSERTIONS ||
                          request.endpoint == Endpoint::AMINO_ACID_INSERTIONS;
   if (assembled) {
      std::string scratch;
      for (int64_t row = 0; row < rows.count; ++row) {
         Json record = Json::object();
         for (size_t i = 0; i < values.size(); ++i) {
            record[columns.field(static_cast<int>(i))->name()] = values[i].json(row, scratch);
         }
         writeRow(std::move(record));
      }
      return out ? arrow::Status::OK() : arrow::Status::IOError("Could not write the response");
   }
   BlockSink sink{.buffer = buffer, .out = out};
   switch (format.kind) {
      case Kind::DELIMITED:
         writeDelimitedRows(rows, this->columns, format, sink);
         break;
      case Kind::TABLE_JSON:
      case Kind::JSON_ARRAY:
      case Kind::SEQUENCES_JSON:
      case Kind::SEQUENCES_NDJSON:
         writeJsonRows(rows, request, format, first_row, sink);
         break;
      case Kind::FASTA:
         writeFastaRows(rows, request, sink);
         break;
   }
   sink.write(true);
   return out ? arrow::Status::OK() : arrow::Status::IOError("Could not write the response");
}

void LapisWriter::finish() {
   switch (format.kind) {
      case Kind::TABLE_JSON:
      case Kind::JSON_ARRAY:
      case Kind::SEQUENCES_JSON:
         out << ']';
         break;
      default:
         break;
   }
}

std::string responseSuffix(const OutputFormat& format, const ResponseInfo& info) {
   return format.kind == Kind::TABLE_JSON ? R"(,"info":)" + infoJson(info) + "}" : "";
}

EncodingStream::Buffer::Buffer(
   std::ostream& sink,
   Encoding encoding,
   std::optional<std::chrono::milliseconds> flush_interval
)
    : sink(sink),
      encoding(encoding),
      flush_interval(flush_interval) {
   if (flush_interval) {
      next_flush = std::chrono::steady_clock::now() + *flush_interval;
   }
   if (encoding == Encoding::GZIP) {
      gzip =
         std::make_unique<Poco::DeflatingOutputStream>(sink, Poco::DeflatingStreamBuf::STREAM_GZIP);
   }
}

void EncodingStream::Buffer::compressPending(ZSTD_EndDirective directive) {
   if (zstd_context == nullptr) {
      zstd_context.reset(ZSTD_createCCtx());
      ZSTD_CCtx_setParameter(zstd_context.get(), ZSTD_c_compressionLevel, ZSTD_LEVEL);
   }
   compressed.resize(ZSTD_CStreamOutSize());
   ZSTD_inBuffer input{.src = pending.data(), .size = pending.size(), .pos = 0};
   size_t remaining = 0;
   do {
      ZSTD_outBuffer output{.dst = compressed.data(), .size = compressed.size(), .pos = 0};
      remaining = ZSTD_compressStream2(zstd_context.get(), &output, &input, directive);
      if (ZSTD_isError(remaining) != 0) {
         throw std::runtime_error(ZSTD_getErrorName(remaining));
      }
      sink.write(compressed.data(), static_cast<std::streamsize>(output.pos));
   } while (directive == ZSTD_e_continue ? input.pos < input.size : remaining != 0);
   pending.clear();
}

std::streamsize EncodingStream::Buffer::xsputn(const char* data, std::streamsize count) {
   switch (encoding) {
      case Encoding::NONE:
         sink.write(data, count);
         break;
      case Encoding::GZIP:
         gzip->write(data, count);
         if (!*gzip) {
            return 0;
         }
         break;
      case Encoding::ZSTD:
         pending.append(data, static_cast<size_t>(count));
         if (zstd_context != nullptr || pending.size() > ZSTD_ONE_SHOT_LIMIT) {
            compressPending(ZSTD_e_continue);
         }
         break;
   }
   flushIfDue();
   return sink ? count : 0;
}

EncodingStream::Buffer::int_type EncodingStream::Buffer::overflow(int_type character) {
   if (traits_type::eq_int_type(character, traits_type::eof())) {
      return traits_type::not_eof(character);
   }
   const char as_char = traits_type::to_char_type(character);
   return xsputn(&as_char, 1) == 1 ? character : traits_type::eof();
}

void EncodingStream::Buffer::flushIfDue() {
   if (!flush_interval) {
      return;
   }
   const auto now = std::chrono::steady_clock::now();
   if (now >= next_flush) {
      next_flush = now + *flush_interval;
      sync();
   }
}

int EncodingStream::Buffer::sync() {
   if (encoding == Encoding::GZIP) {
      gzip->flush();
   } else if (encoding == Encoding::ZSTD) {
      compressPending(ZSTD_e_flush);
   }
   sink.flush();
   return sink ? 0 : -1;
}

void EncodingStream::Buffer::finish() {
   if (encoding == Encoding::GZIP) {
      gzip->close();
   } else if (encoding == Encoding::ZSTD && zstd_context != nullptr) {
      compressPending(ZSTD_e_end);
   } else if (encoding == Encoding::ZSTD) {
      sink << zstd(pending);
   }
}

EncodingStream::EncodingStream(
   std::ostream& sink,
   Encoding encoding,
   std::optional<std::chrono::milliseconds> flush_interval
)
    : std::ostream(nullptr),
      buffer(sink, encoding, flush_interval) {
   rdbuf(&buffer);
}

void EncodingStream::finish() {
   if (!*this) {
      throw std::runtime_error("Failed to write the complete response body");
   }
   buffer.finish();
   if (!buffer.sink) {
      throw std::runtime_error("Failed to write the complete response body");
   }
}

void sendNotFound(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const std::string& instance_name,
   const std::string& path_prefix
) {
   response.setStatusAndReason(Poco::Net::HTTPResponse::HTTP_NOT_FOUND);
   const std::string accept = request.has("Accept") ? request.get("Accept") : "";
   std::string body;
   if (accept.contains("text/html")) {
      const auto base = "http://" + request.getHost() + path_prefix + "/";
      response.setContentType("text/html");
      body =
         "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n    <meta charset=\"UTF-8\">\n"
         "    <title>LAPIS - Error 404</title>\n</head>\n<body>\n    <h1>LAPIS - " +
         instance_name + "</h1>\n    <h3>Page not found!</h3>\n    <div>\n        <a href=\"" +
         base + "\">Back to landing page</a>\n    </div>\n    <div>\n        <a href=\"" + base +
         "swagger-ui/index.html\">Visit our swagger-ui</a>\n    </div>\n</body>\n</html>";
   } else {
      auto path = Poco::URI(request.getURI()).getPath();
      if (path.starts_with('/')) {
         path.erase(0, 1);
      }
      Json problem;
      problem["detail"] = "No static resource " + path + ".";
      problem["status"] = 404;
      problem["title"] = "Not Found";
      response.setContentType("application/problem+json");
      body = problem.dump();
   }
   response.sendBuffer(body.data(), body.size());
}

void sendError(
   Poco::Net::HTTPServerResponse& response,
   Poco::Net::HTTPResponse::HTTPStatus status,
   const std::string& detail,
   const ResponseInfo& info
) {
   Json error;
   error["detail"] = detail;
   error["status"] = static_cast<int>(status);
   error["title"] = Poco::Net::HTTPResponse::getReasonForStatus(status);
   error["type"] = "about:blank";
   const auto body = R"({"error":)" + error.dump() + R"(,"info":)" + infoJson(info) + "}";
   response.erase("Content-Encoding");
   response.erase("Content-Disposition");
   response.setStatusAndReason(status);
   response.setContentType("application/json");
   response.sendBuffer(body.data(), body.size());
}

}  // namespace rhydb_app::lapis
