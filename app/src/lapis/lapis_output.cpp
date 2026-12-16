#include "lapis/lapis_output.h"

#include <algorithm>
#include <regex>
#include <sstream>

#include <Poco/DeflatingStream.h>
#include <Poco/URI.h>
#include <zstd.h>

namespace rhydb_app::lapis {

using Json = nlohmann::ordered_json;

namespace {

const std::vector<std::string> MUTATION_COLUMNS = {
   "mutation", "count", "coverage", "proportion", "sequenceName", "mutationFrom", "mutationTo", "position"
};
const std::vector<std::string> INSERTION_COLUMNS = {
   "insertion", "count", "insertedSymbols", "position", "sequenceName"
};
const std::string REPORT_TO =
   "Please report to https://github.com/GenSpectrum/LAPIS/issues in case you encounter any "
   "unexpected issues. Please include the request ID and the requestInfo in your report.";

bool contains(const std::vector<std::string>& items, const std::string& item) {
   return std::ranges::find(items, item) != items.end();
}

std::string text(const Json& value) {
   return value.is_string() ? value.get<std::string>() : value.dump();
}

LapisTable mutationsTable(const LapisRequest& request, const LapisSchema& schema, std::vector<Json> rows) {
   const bool nucleotide = request.endpoint == Endpoint::NUCLEOTIDE_MUTATIONS;
   auto requested = [&](const std::string& field) {
      return request.fields.empty() || contains(request.fields, field);
   };
   LapisTable table;
   for (const auto& column : MUTATION_COLUMNS) {
      if (requested(column)) {
         table.columns.push_back(column);
      }
   }
   for (auto& row : rows) {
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
      table.rows.push_back(std::move(out));
   }
   return table;
}

LapisTable insertionsTable(const LapisRequest& request, const LapisSchema& schema, std::vector<Json> rows) {
   const bool null_sequence_name =
      request.endpoint == Endpoint::NUCLEOTIDE_INSERTIONS && schema.isSingleSegmented();
   LapisTable table{.columns = INSERTION_COLUMNS};
   for (auto& row : rows) {
      const Json sequence_name = null_sequence_name ? Json() : row["sequenceName"];
      const auto prefix = sequence_name.is_null() ? "" : text(sequence_name) + ":";
      Json out;
      out["insertion"] =
         "ins_" + prefix + text(row["position"]) + ":" + text(row["insertedSymbols"]);
      out["count"] = row["count"];
      out["insertedSymbols"] = row["insertedSymbols"];
      out["position"] = row["position"];
      out["sequenceName"] = sequence_name;
      table.rows.push_back(std::move(out));
   }
   return table;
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


enum class Format { JSON, CSV, TSV };

struct FormatChoice {
   Format format = Format::JSON;
   bool headers = true;
   bool escaped = false;  // IANA TSV: escape newlines and tabs instead of quoting
};

FormatChoice chooseFormat(const Poco::Net::HTTPServerRequest& request, const std::string& data_format) {
   if (data_format == "csv") {
      return {Format::CSV, true};
   }
   if (data_format == "csv-without-headers") {
      return {Format::CSV, false};
   }
   if (data_format == "tsv") {
      return {Format::TSV, true};
   }
   if (data_format == "json") {
      return {Format::JSON, true};
   }
   if (data_format == "tsv-escaped") {
      return {Format::TSV, true, true};
   }
   if (!data_format.empty()) {
      throw LapisNotAcceptable("Unsupported dataFormat: " + data_format);
   }
   const std::string accept = request.has("Accept") ? request.get("Accept") : "";
   const bool headers = !accept.contains("headers=false");
   if (accept.contains("text/csv")) {
      return {Format::CSV, headers};
   }
   if (accept.contains("text/tab-separated-values")) {
      return {Format::TSV, headers};
   }
   return {Format::JSON, true};
}

std::string gzip(const std::string& input) {
   std::ostringstream output;
   Poco::DeflatingOutputStream deflater(output, Poco::DeflatingStreamBuf::STREAM_GZIP);
   deflater << input;
   deflater.close();
   return output.str();
}

std::string zstd(const std::string& input) {
   std::string output(ZSTD_compressBound(input.size()), '\0');
   const size_t size = ZSTD_compress(output.data(), output.size(), input.data(), input.size(), 3);
   if (ZSTD_isError(size) != 0) {
      throw std::runtime_error(ZSTD_getErrorName(size));
   }
   output.resize(size);
   return output;
}

/// LAPIS semantics: the `compression` property makes the body a .gz/.zst file
/// (Content-Type application/gzip|zstd); otherwise Accept-Encoding gives Content-Encoding
/// (zstd preferred), except for downloads.
void sendBody(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const std::string& extension,
   std::string body
) {
   const auto& compression = lapis_request.compression;
   if (lapis_request.download_as_file) {
      auto name = lapis_request.download_file_basename.empty()
                     ? endpointName(lapis_request.endpoint)
                     : lapis_request.download_file_basename;
      name += "." + extension;
      if (!compression.empty()) {
         name += compression == "gzip" ? ".gz" : ".zst";
      }
      response.set(
         "Content-Disposition", "attachment; filename=" + name + "; filename*=UTF-8''" + name
      );
   }
   if (!compression.empty()) {
      response.setContentType(compression == "gzip" ? "application/gzip" : "application/zstd");
      body = compression == "gzip" ? gzip(body) : zstd(body);
   } else if (!lapis_request.download_as_file && request.has("Accept-Encoding")) {
      const auto accepted = request.get("Accept-Encoding");
      if (accepted.contains("zstd")) {
         response.set("Content-Encoding", "zstd");
         body = zstd(body);
      } else if (accepted.contains("gzip")) {
         response.set("Content-Encoding", "gzip");
         body = gzip(body);
      }
   }
   response.sendBuffer(body.data(), body.size());
}

}  // namespace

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

LapisTable toLapisTable(const LapisRequest& request, const LapisSchema& schema, std::vector<Json> rows) {
   switch (request.endpoint) {
      case Endpoint::NUCLEOTIDE_MUTATIONS:
      case Endpoint::AMINO_ACID_MUTATIONS:
         return mutationsTable(request, schema, std::move(rows));
      case Endpoint::NUCLEOTIDE_INSERTIONS:
      case Endpoint::AMINO_ACID_INSERTIONS:
         return insertionsTable(request, schema, std::move(rows));
      case Endpoint::AGGREGATED: {
         LapisTable table{.columns = request.fields, .rows = std::move(rows)};
         table.columns.emplace_back("count");
         return table;
      }
      case Endpoint::DETAILS: {
         LapisTable table{.columns = request.fields, .rows = std::move(rows)};
         if (table.columns.empty()) {
            for (const auto& field : schema.metadata) {
               table.columns.push_back(field.name);
            }
         }
         return table;
      }
   }
   return {};
}

std::string toDelimited(const LapisTable& table, char delimiter, bool with_headers, bool escaped) {
   std::string out;
   auto append_record = [&](const auto& values) {
      for (size_t i = 0; i < values.size(); ++i) {
         if (i > 0) {
            out += delimiter;
         }
         appendField(out, values[i], delimiter, i == 0, escaped);
      }
      out += '\n';
   };
   if (with_headers) {
      std::vector<Json> header(table.columns.begin(), table.columns.end());
      append_record(header);
   }
   for (const auto& row : table.rows) {
      std::vector<Json> values;
      for (const auto& column : table.columns) {
         values.push_back(row.contains(column) ? row.at(column) : Json());
      }
      append_record(values);
   }
   return out;
}

void sendTable(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const LapisTable& table,
   const ResponseInfo& info
) {
   const auto choice = chooseFormat(request, lapis_request.data_format);
   std::string body;
   std::string extension;
   if (choice.format == Format::JSON && lapis_request.download_as_file) {
      response.setContentType("application/json");
      extension = "json";
      body = "[";
      for (size_t i = 0; i < table.rows.size(); ++i) {
         body += (i > 0 ? "," : "") + table.rows[i].dump();
      }
      body += "]";
   } else if (choice.format == Format::JSON) {
      response.setContentType("application/json");
      extension = "json";
      body = R"({"data":[)";
      for (size_t i = 0; i < table.rows.size(); ++i) {
         if (i > 0) {
            body += ',';
         }
         body += table.rows[i].dump();
      }
      body += R"(],"info":)" + infoJson(info) + "}";
   } else {
      const bool csv = choice.format == Format::CSV;
      response.setContentType(
         !choice.headers ? "text/plain;charset=UTF-8"
         : csv           ? "text/csv;charset=UTF-8"
                         : "text/tab-separated-values;charset=UTF-8"
      );
      body = toDelimited(table, csv ? ',' : '\t', choice.headers, choice.escaped);
      extension = csv ? "csv" : "tsv";
   }
   sendBody(request, response, lapis_request, extension, std::move(body));
}

std::string fillFastaHeader(
   const std::string& header_template,
   const Json& row,
   const std::string& sequence_name
) {
   static const std::regex PLACEHOLDER{R"(\{([^}]+)\})"};
   std::string result;
   auto last = header_template.cbegin();
   for (auto iter = std::sregex_iterator(header_template.begin(), header_template.end(), PLACEHOLDER);
        iter != std::sregex_iterator();
        ++iter) {
      result.append(last, header_template.cbegin() + iter->position());
      last = header_template.cbegin() + iter->position() + iter->length();
      auto name = (*iter)[1].str();
      std::ranges::transform(name, name.begin(), [](unsigned char c) { return std::tolower(c); });
      if (name == ".segment" || name == ".gene") {
         result += sequence_name;
         continue;
      }
      for (const auto& [key, value] : row.items()) {
         std::string lowered = key;
         std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) { return std::tolower(c); });
         if (lowered == name) {
            result += value.is_null() ? "" : text(value);
            break;
         }
      }
   }
   result.append(last, header_template.cend());
   return result;
}

void sendSequences(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const std::vector<Json>& rows
) {
   const std::string prefix = "unaligned_";
   auto strip = [&](const std::string& key) {
      return lapis_request.endpoint == Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES &&
                   key.starts_with(prefix)
                ? key.substr(prefix.size())
                : key;
   };
   std::string body;
   std::string extension;
   switch (lapis_request.sequences_format) {
      case SequencesFormat::FASTA:
         response.setContentType("text/x-fasta;charset=UTF-8");
         extension = "fasta";
         for (const auto& row : rows) {
            for (const auto& name : lapis_request.sequence_names) {
               const auto column = sequenceColumn(lapis_request.endpoint, name);
               if (!row.contains(column) || row[column].is_null()) {
                  continue;
               }
               body += ">" + fillFastaHeader(lapis_request.fasta_header_template, row, name) + "\n";
               body += row[column].get<std::string>() + "\n";
            }
         }
         break;
      case SequencesFormat::JSON:
      case SequencesFormat::NDJSON: {
         const bool ndjson = lapis_request.sequences_format == SequencesFormat::NDJSON;
         response.setContentType(ndjson ? "application/x-ndjson" : "application/json");
         extension = ndjson ? "ndjson" : "json";
         body = ndjson ? "" : "[";
         for (size_t i = 0; i < rows.size(); ++i) {
            Json out;
            for (const auto& [key, value] : rows[i].items()) {
               out[strip(key)] = value;
            }
            if (!ndjson && i > 0) {
               body += ',';
            }
            body += out.dump() + (ndjson ? "\n" : "");
         }
         body += ndjson ? "" : "]";
         break;
      }
   }
   sendBody(request, response, lapis_request, extension, std::move(body));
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
      body = "<!DOCTYPE html>\n<html lang=\"en\">\n<head>\n    <meta charset=\"UTF-8\">\n"
             "    <title>LAPIS - Error 404</title>\n</head>\n<body>\n    <h1>LAPIS - " +
             instance_name +
             "</h1>\n    <h3>Page not found!</h3>\n    <div>\n        <a href=\"" + base +
             "\">Back to landing page</a>\n    </div>\n    <div>\n        <a href=\"" + base +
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
   response.setStatusAndReason(status);
   response.setContentType("application/json");
   response.sendBuffer(body.data(), body.size());
}

}  // namespace rhydb_app::lapis
