#include "lapis/lapis_output.h"

#include <algorithm>
#include <stdexcept>
#include <utility>

#include <Poco/DeflatingStream.h>
#include <Poco/URI.h>
#include <zstd.h>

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
   "position"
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

/// commons-csv QuoteMode.MINIMAL as used by CSVFormat.DEFAULT; null is printed unquoted as "".
void appendField(
   std::string& out,
   const Json& value,
   char delimiter,
   bool first_in_record,
   bool escaped
) {
   if (value.is_null()) {
      return;
   }
   const auto field = text(value);
   if (escaped) {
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
   } else if (static_cast<unsigned char>(field.front()) <= '#') {
      quote = true;
   } else if (field.find_first_of(std::string{'\n', '\r', '"', delimiter}) != std::string::npos) {
      quote = true;
   } else if (static_cast<unsigned char>(field.back()) <= ' ') {
      quote = true;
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
               .extension = "fasta"
            };
         case SequencesFormat::JSON:
            return {
               .kind = Kind::SEQUENCES_JSON, .content_type = "application/json", .extension = "json"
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
   format.content_type = !format.headers ? "text/plain;charset=UTF-8"
                         : csv           ? "text/csv;charset=UTF-8"
                                         : "text/tab-separated-values;charset=UTF-8";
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
                     ? endpointName(lapis_request.endpoint)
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
         for (const auto& name : request.sequence_names) {
            const auto column = sequenceColumn(request.endpoint, name);
            if (!row.contains(column) || row[column].is_null()) {
               continue;
            }
            out << '>' << fillFastaHeader(request.fasta_header_template, row, name) << '\n'
                << row[column].get_ref<const std::string&>() << '\n';
         }
         break;
      case Kind::SEQUENCES_JSON:
      case Kind::SEQUENCES_NDJSON: {
         const std::string prefix = "unaligned_";
         const bool strip = request.endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES;
         Json record;
         for (auto& [key, value] : row.items()) {
            record[strip && key.starts_with(prefix) ? key.substr(prefix.size()) : key] =
               std::move(value);
         }
         if (format.kind == Kind::SEQUENCES_JSON && !first) {
            out << ',';
         }
         out << record.dump();
         if (format.kind == Kind::SEQUENCES_NDJSON) {
            out << '\n';
         }
         break;
      }
   }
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
   ZSTD_inBuffer input{pending.data(), pending.size(), 0};
   size_t remaining = 0;
   do {
      ZSTD_outBuffer output{compressed.data(), compressed.size(), 0};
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

std::string fillFastaHeader(
   const std::string& header_template,
   const Json& row,
   const std::string& sequence_name
) {
   std::string result;
   size_t last = 0;
   for (const auto& placeholder : fastaPlaceholders(header_template)) {
      result.append(header_template, last, placeholder.offset - last);
      last = placeholder.offset + placeholder.length;
      auto name = placeholder.name;
      std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
      if (name == ".segment" || name == ".gene") {
         result += sequence_name;
         continue;
      }
      for (const auto& [key, value] : row.items()) {
         std::string lowered = key;
         std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) {
            return std::tolower(c);
         });
         if (lowered == name) {
            result += value.is_null() ? "" : text(value);
            break;
         }
      }
   }
   result.append(header_template, last);
   return result;
}

void sendNotFound(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const std::string& instance_name
) {
   response.setStatusAndReason(Poco::Net::HTTPResponse::HTTP_NOT_FOUND);
   const std::string accept = request.has("Accept") ? request.get("Accept") : "";
   std::string body;
   if (accept.contains("text/html")) {
      const auto base = "http://" + request.getHost() + "/";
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
