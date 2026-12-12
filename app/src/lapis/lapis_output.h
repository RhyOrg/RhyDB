#pragma once

#include <optional>
#include <string>
#include <vector>

#include <Poco/Net/HTTPResponse.h>
#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>
#include <nlohmann/json.hpp>

#include "lapis/lapis_query.h"

namespace rhydb_app::lapis {

/// The `info` object of LAPIS' JSON responses.
struct ResponseInfo {
   std::optional<std::string> data_version;
   std::string request_id;
   std::string request_info;
   std::string rhydb_version;
};

/// A LAPIS result: rows plus the column order used for CSV/TSV.
struct LapisTable {
   std::vector<std::string> columns;
   std::vector<nlohmann::ordered_json> rows;
};

/// The `info` object as JSON text.
std::string infoJson(const ResponseInfo& info);

/// Turns RhyDB's result rows into LAPIS' response records (assembled `mutation`/`insertion`
/// strings, null `sequenceName` for single-segmented genomes, column order).
LapisTable toLapisTable(
   const LapisRequest& request,
   const LapisSchema& schema,
   std::vector<nlohmann::ordered_json> rows
);

/// CSV/TSV with commons-csv DEFAULT quoting (as LAPIS), exposed for tests.
std::string toDelimited(
   const LapisTable& table,
   char delimiter,
   bool with_headers,
   bool escaped = false
);

void sendTable(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const LapisTable& table,
   const ResponseInfo& info
);

/// FASTA / JSON array / NDJSON of the sequence endpoints.
void sendSequences(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const std::vector<nlohmann::ordered_json>& rows
);

/// FASTA header from LAPIS' template: `{field}` (case-insensitive), `{.segment}`, `{.gene}`.
std::string fillFastaHeader(
   const std::string& header_template,
   const nlohmann::ordered_json& row,
   const std::string& sequence_name
);

/// LAPIS' 404: an HTML page with links if the client accepts HTML, else problem+json.
void sendNotFound(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const std::string& instance_name
);

void sendError(
   Poco::Net::HTTPServerResponse& response,
   Poco::Net::HTTPResponse::HTTPStatus status,
   const std::string& detail,
   const ResponseInfo& info
);

}  // namespace rhydb_app::lapis
