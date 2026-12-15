#pragma once

#include <chrono>
#include <memory>
#include <optional>
#include <ostream>
#include <streambuf>
#include <string>
#include <vector>

#include <Poco/DeflatingStream.h>
#include <Poco/Net/HTTPResponse.h>
#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>
#include <arrow/compute/exec.h>
#include <arrow/status.h>
#include <arrow/type_fwd.h>
#include <zstd.h>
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

/// The `info` object as JSON text.
std::string infoJson(const ResponseInfo& info);

/// How the result of a `/sample/<endpoint>` request is rendered, decided before the query runs.
struct OutputFormat {
   enum class Kind {
      TABLE_JSON,  // {"data":[...],"info":{...}}
      JSON_ARRAY,  // [...], for JSON downloads
      DELIMITED,   // CSV or TSV
      FASTA,
      SEQUENCES_JSON,
      SEQUENCES_NDJSON,
   };
   Kind kind = Kind::TABLE_JSON;
   char delimiter = ',';
   bool headers = true;
   bool escaped = false;  // IANA TSV: escape newlines and tabs instead of quoting
   std::string content_type;
   std::string extension;
};

/// The format from `dataFormat`, else from the Accept header. Throws LapisNotAcceptable.
OutputFormat chooseOutput(const LapisRequest& request, const std::string& accept);

enum class Encoding { NONE, GZIP, ZSTD };

/// Sets Content-Type, Content-Disposition and Content-Encoding as LAPIS does and returns how the
/// body is to be encoded: the `compression` property makes the body a .gz/.zst file; otherwise
/// Accept-Encoding gives Content-Encoding (zstd preferred), except for downloads.
Encoding setBodyHeaders(
   const Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const LapisRequest& lapis_request,
   const OutputFormat& format
);

/// Writes RhyDB's result rows as LAPIS records (assembled `mutation`/`insertion` strings, null
/// `sequenceName` for single-segmented genomes, column order) in the chosen format, row by row.
/// The constructor writes the opening (`[`, CSV header, ...), `finish()` the closing. For
/// TABLE_JSON the closing stops before `info`, which `responseSuffix` adds.
///
/// `writeBatch` formats result batches straight from their Arrow columns. `writeRow` writes one
/// JSON record, for the mutation and insertion records that are assembled per row; it supports
/// only the table formats (JSON, CSV, TSV) and gives the same bytes as `writeBatch` for a row with
/// the same values (pinned by the LapisBatchOutput tests).
class LapisWriter {
   const LapisRequest& request;
   const LapisSchema& schema;
   OutputFormat format;
   std::ostream& out;
   std::vector<std::string> columns;
   std::string line;
   std::string buffer;  // output of writeBatch not yet written to `out`
   bool first_row = true;

   void writeRecord(const std::vector<nlohmann::ordered_json>& values);
   [[nodiscard]] nlohmann::ordered_json lapisRecord(nlohmann::ordered_json row) const;

  public:
   LapisWriter(
      const LapisRequest& request,
      const LapisSchema& schema,
      OutputFormat format,
      std::ostream& out
   );

   void writeRow(nlohmann::ordered_json row);
   arrow::Status writeBatch(const arrow::compute::ExecBatch& batch, const arrow::Schema& columns);
   void finish();
};

/// What follows the writer's output: `,"info":{...}}` for TABLE_JSON, else nothing.
std::string responseSuffix(const OutputFormat& format, const ResponseInfo& info);

/// Encodes what is written to it (gzip, zstd or not at all) into `sink`. `finish()` writes the end
/// of the encoding. A zstd body of up to ZSTD_ONE_SHOT_LIMIT bytes is compressed in one call, as
/// ZSTD_compress does (frame with content size); a larger one is compressed as a stream.
///
/// With a `flush_interval`, what was written is encoded and `sink` flushed at least that often
/// while writes come in, so that a slow result reaches the client as it is produced.
class EncodingStream : public std::ostream {
  public:
   static constexpr size_t ZSTD_ONE_SHOT_LIMIT = size_t{1024} * 1024;
   static constexpr std::chrono::milliseconds DEFAULT_FLUSH_INTERVAL{50};

  private:
   class Buffer : public std::streambuf {
     public:
      std::ostream& sink;
      Encoding encoding;
      std::optional<std::chrono::milliseconds> flush_interval;
      std::chrono::steady_clock::time_point next_flush;
      std::unique_ptr<Poco::DeflatingOutputStream> gzip;
      // Set once the body outgrew the one-shot limit or was flushed
      std::unique_ptr<ZSTD_CCtx, size_t (*)(ZSTD_CCtx*)> zstd_context{nullptr, ZSTD_freeCCtx};
      std::string pending;  // zstd input not yet compressed
      std::string compressed;

      Buffer(
         std::ostream& sink,
         Encoding encoding,
         std::optional<std::chrono::milliseconds> flush_interval
      );

      void compressPending(ZSTD_EndDirective directive);
      void flushIfDue();
      void finish();

     protected:
      std::streamsize xsputn(const char* data, std::streamsize count) override;
      int_type overflow(int_type character) override;
      int sync() override;
   };

   Buffer buffer;

  public:
   EncodingStream(
      std::ostream& sink,
      Encoding encoding,
      std::optional<std::chrono::milliseconds> flush_interval = DEFAULT_FLUSH_INTERVAL
   );

   /// Throws if a write failed.
   void finish();
};

/// LAPIS' 404: an HTML page with links if the client accepts HTML, else problem+json.
void sendNotFound(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const std::string& instance_name,
   const std::string& path_prefix = ""  // "/<table>" when routed under a table prefix
);

/// A LAPIS error response. Drops body headers set for a result that could not be sent.
void sendError(
   Poco::Net::HTTPServerResponse& response,
   Poco::Net::HTTPResponse::HTTPStatus status,
   const std::string& detail,
   const ResponseInfo& info
);

}  // namespace rhydb_app::lapis
