#include "lapis/lapis_handler.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <ctime>
#include <exception>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <optional>
#include <set>
#include <stdexcept>
#include <streambuf>
#include <string_view>
#include <utility>
#include <variant>

#include <Poco/Net/HTMLForm.h>
#include <Poco/StreamCopier.h>
#include <Poco/URI.h>
#include <spdlog/spdlog.h>
#include <yaml-cpp/yaml.h>
#include <nlohmann/json.hpp>

#include <rhydb/initialize/initializer.h>
#include <rhydb/initialize/lineage_relation_table.h>
#include <rhydb/query_engine/command/write_command.h>
#include <rhydb/query_engine/exec_node/ndjson_sink.h>
#include <rhydb/query_engine/planner.h>
#include <rhydb/schema/builtin_tables.h>

#include "bad_request.h"
#include "lapis/lapis_cache.h"
#include "lapis/lapis_output.h"
#include "lapis/per_database.h"
#include "query_response.h"
#include "response_body_stream.h"

namespace rhydb_app::lapis {

using Json = nlohmann::ordered_json;

namespace {

const uint64_t TIMEOUT_IN_SECONDS = 120;

/// A query result is sent before it is complete once it outgrows this (see ResponseBodyStream).
const size_t RESPONSE_BUFFER_LIMIT = size_t{1024} * 1024;

/// Splits the NDJSON that RhyDB's sink writes into rows. An exception thrown while handling a row
/// (e.g. the client went away) ends the rows; `finish()` rethrows it, as the stream swallows it.
class NdjsonRows : public std::streambuf {
   std::function<void(Json)> on_row;
   std::string partial;
   std::exception_ptr failure;

   void flushLine() {
      if (!partial.empty()) {
         on_row(Json::parse(partial));
         partial.clear();
      }
   }

  protected:
   std::streamsize xsputn(const char* data, std::streamsize count) override {
      if (failure) {
         return 0;
      }
      try {
         const std::string_view text(data, static_cast<size_t>(count));
         size_t start = 0;
         for (size_t end = text.find('\n'); end != std::string_view::npos;
              end = text.find('\n', start)) {
            partial.append(text.substr(start, end - start));
            flushLine();
            start = end + 1;
         }
         partial.append(text.substr(start));
      } catch (...) {
         failure = std::current_exception();
         return 0;
      }
      return count;
   }

   int_type overflow(int_type character) override {
      if (traits_type::eq_int_type(character, traits_type::eof())) {
         return traits_type::not_eof(character);
      }
      const char as_char = traits_type::to_char_type(character);
      return xsputn(&as_char, 1) == 1 ? character : traits_type::eof();
   }

  public:
   explicit NdjsonRows(std::function<void(Json)> on_row)
       : on_row(std::move(on_row)) {}

   void rethrowFailure() const {
      if (failure) {
         std::rethrow_exception(failure);
      }
   }

   void finish() {
      rethrowFailure();
      flushLine();
   }
};

rhydb::query_engine::QueryPlan planQuery(
   rhydb::Database& database,
   const std::string& query,
   const rhydb::config::QueryOptions& query_options,
   const std::string& request_id
) {
   SPDLOG_INFO("Request Id [{}] - LAPIS shim query: {}", request_id, query);
   auto parsed = rhydb::query_engine::command::parseRequest(query, database.tables);
   auto* query_node = std::get_if<rhydb::query_engine::operators::QueryNodePtr>(&parsed);
   if (query_node == nullptr) {
      throw BadRequest("not a read query");
   }
   return rhydb::query_engine::Planner::planQuery(
      std::move(*query_node), database.tables, query_options, request_id
   );
}

/// Runs the plan and hands each result row to `on_row`.
void executeQuery(rhydb::query_engine::QueryPlan& plan, std::function<void(Json)> on_row) {
   NdjsonRows rows{std::move(on_row)};
   std::ostream ndjson{&rows};
   rhydb::query_engine::exec_node::NdjsonSink sink{&ndjson, plan.results_schema};
   try {
      plan.executeAndWrite(sink, TIMEOUT_IN_SECONDS);
   } catch (...) {
      rows.rethrowFailure();
      throw;
   }
   rows.finish();
}

/// Hands each result batch to the writer.
class WriterSink : public rhydb::query_engine::exec_node::ArrowBatchSink {
   LapisWriter& writer;
   const arrow::Schema& columns;

  public:
   WriterSink(LapisWriter& writer, const arrow::Schema& columns)
       : writer(writer),
         columns(columns) {}

   arrow::Status writeBatch(const arrow::compute::ExecBatch& batch) override {
      return writer.writeBatch(batch, columns);
   }

   arrow::Status finish() override { return arrow::Status::OK(); }
};

std::vector<Json> runQuery(
   rhydb::Database& database,
   const std::string& query,
   const rhydb::config::QueryOptions& query_options,
   const std::string& request_id
) {
   auto plan = planQuery(database, query, query_options, request_id);
   std::vector<Json> rows;
   executeQuery(plan, [&](Json row) { rows.push_back(std::move(row)); });
   return rows;
}

std::optional<FieldType> fieldType(std::string type) {
   if (type.starts_with("DICTIONARY_ENCODED(")) {
      type = type.substr(19, type.size() - 20);
   }
   if (type == "STRING" || type == "ZSTD_COMPRESSED_STRING") {
      return FieldType::STRING;
   }
   if (type == "DATE32") {
      return FieldType::DATE;
   }
   if (type == "INT32" || type == "INT64") {
      return FieldType::INT;
   }
   if (type == "FLOAT" || type == "DOUBLE") {
      return FieldType::FLOAT;
   }
   if (type == "BOOL") {
      return FieldType::BOOLEAN;
   }
   return std::nullopt;
}

/// RhyDB's saved schema keeps no column order, but LAPIS answers in config order (details
/// without `fields`, CSV/TSV headers): take the order from the LAPIS database config if given.
void orderLikeConfig(std::vector<MetadataField>& metadata, const std::string& config_path) {
   std::vector<std::string> order;
   for (const auto& field : YAML::LoadFile(config_path)["schema"]["metadata"]) {
      order.push_back(field["name"].as<std::string>());
   }
   auto rank = [&](const MetadataField& field) {
      return std::ranges::find(order, field.name) - order.begin();
   };
   std::ranges::stable_sort(metadata, {}, rank);
}

}  // namespace

/// Everything LAPIS reads from database_config.yaml and reference_genomes.json, recovered from
/// the loaded database itself.
LapisSchema introspectSchema(
   rhydb::Database& database,
   const rhydb::config::QueryOptions& options,
   const std::string& request_id,
   const LapisTarget& target
) {
   LapisSchema schema;
   schema.table = target.table;
   const rhydb::schema::TableName table_name{target.table};
   if (!database.tables.contains(table_name)) {
      throw LapisNotFound("No table '" + target.table + "'");
   }
   // The sequence columns of the table, in reference genome order. Preprocessing records them in
   // `column_references`; the reference sequence names in `reference_genomes` are prefixed with
   // `<table>_` for a table other than `data`. Databases without `column_references` only have
   // the unprefixed sequences of `data`.
   const bool has_column_references = database.tables.contains(
      rhydb::schema::TableName{
         std::string{rhydb::initialize::Initializer::COLUMN_REFERENCES_TABLE_NAME}
      }
   );
   const auto add_sequence = [&](const Json& name, const Json& type) {
      (type == rhydb::schema::REFERENCE_GENOMES_NUCLEOTIDE_TYPE ? schema.nucleotide_sequences
                                                                : schema.genes)
         .push_back(name.get<std::string>());
   };
   if (has_column_references) {
      for (const auto& row : runQuery(
              database,
              R"("column_references".filter("table_name" = )" + quoteString(target.table) +
                 R"().project({"column_name", "reference_type"}))",
              options,
              request_id
           )) {
         add_sequence(row["column_name"], row["reference_type"]);
      }
   } else {
      for (const auto& row : runQuery(
              database, R"("reference_genomes".project({"name", "type"}))", options, request_id
           )) {
         add_sequence(row["name"], row["type"]);
      }
   }
   std::set<std::string> sequence_columns(schema.genes.begin(), schema.genes.end());
   for (const auto& name : schema.nucleotide_sequences) {
      sequence_columns.insert(name);
      sequence_columns.insert("unaligned_" + name);
   }
   std::set<std::string> lineage_tables;
   for (const auto& row : runQuery(
           database, R"("lineage_definitions".project({"column_name"}))", options, request_id
        )) {
      lineage_tables.insert(row["column_name"].get<std::string>());
   }
   for (const auto& row :
        runQuery(database, quoteIdentifier(target.table) + ".schema()", options, request_id)) {
      const auto name = row["fieldName"].get<std::string>();
      const auto type = fieldType(row["type"].get<std::string>());
      if (sequence_columns.contains(name) || !type) {
         continue;
      }
      // the lineage tables of `<column>` are `<table>_<column>` (`<column>` for `data`)
      const auto lineage_table = rhydb::initialize::Initializer::preprocessedName(table_name, name);
      const bool is_lineage = lineage_tables.contains(lineage_table);
      schema.metadata.push_back({
         .name = name,
         .type = *type,
         .is_lineage = is_lineage,
         .lineage_table = is_lineage ? lineage_table : "",
      });
   }
   if (target.database_config) {
      orderLikeConfig(schema.metadata, *target.database_config);
   }
   const auto& table_schema = database.schema.tables.at(table_name);
   if (table_schema->primary_key) {
      schema.primary_key = table_schema->primary_key->name;
   }
   return schema;
}

LapisTarget LapisTarget::unprefixed() {
   LapisTarget target;
   if (const char* config_path = std::getenv("LAPIS_SHIM_DATABASE_CONFIG")) {
      target.database_config = config_path;
   }
   return target;
}

LapisTarget LapisTarget::forTable(const std::string& table) {
   LapisTarget target{.table = table, .path_prefix = "/" + table};
   if (const char* config_dir = std::getenv("LAPIS_SHIM_DATABASE_CONFIG_DIR")) {
      const auto config_path = std::filesystem::path{config_dir} / table / "database_config.yaml";
      if (std::filesystem::exists(config_path)) {
         target.database_config = config_path.string();
      }
   }
   return target;
}

std::string LapisTarget::instanceName() const {
   if (!database_config) {
      return "rhydb";
   }
   static std::mutex mutex;
   static std::map<std::string, std::string> cache;
   const std::scoped_lock lock(mutex);
   if (!cache.contains(*database_config)) {
      const auto node = YAML::LoadFile(*database_config)["schema"]["instanceName"];
      cache[*database_config] = node ? node.as<std::string>() : "rhydb";
   }
   return cache[*database_config];
}

bool isLapisTable(
   rhydb::Database& database,
   const std::string& table,
   const rhydb::config::QueryOptions& options
) {
   if (table.empty() || !database.tables.contains(rhydb::schema::TableName{table})) {
      return false;
   }
   if (
      table == rhydb::schema::REFERENCE_GENOMES_TABLE_NAME ||
      table == rhydb::schema::LINEAGE_DEFINITIONS_TABLE_NAME ||
      table == rhydb::initialize::Initializer::COLUMN_REFERENCES_TABLE_NAME
   ) {
      return false;
   }
   return std::ranges::none_of(
      runQuery(database, R"("lineage_definitions".project({"column_name"}))", options, ""),
      [&](const Json& row) {
         const auto lineage_table = row["column_name"].get<std::string>();
         return table == lineage_table ||
                table == rhydb::initialize::lineageAliasTableName(lineage_table);
      }
   );
}

namespace {

/// What the shim derives from a loaded database once per table, instead of on every request.
struct DatabaseState {
   std::shared_ptr<const LapisSchema> schema;
   std::shared_ptr<ResultCache> cache;  // shared by all tables of the database; null if disabled
};

const size_t DEFAULT_CACHE_BYTES = size_t{64} * 1024 * 1024;
/// Results of downloads and of requests with a limit this large are not cached.
const int CACHE_MAX_LIMIT = 5000;

/// The result cache budget per database: env RHYDB_LAPIS_CACHE_BYTES, 0 disables the cache.
size_t cacheBytes() {
   static const size_t bytes = [] {
      const char* value = std::getenv("RHYDB_LAPIS_CACHE_BYTES");
      if (value == nullptr) {
         return DEFAULT_CACHE_BYTES;
      }
      try {
         return static_cast<size_t>(std::stoull(value));
      } catch (const std::exception&) {
         SPDLOG_WARN("Ignoring invalid RHYDB_LAPIS_CACHE_BYTES={}", value);
         return DEFAULT_CACHE_BYTES;
      }
   }();
   return bytes;
}

bool isCacheable(const LapisRequest& request) {
   return !request.download_as_file && (!request.limit || *request.limit < CACHE_MAX_LIMIT);
}

DatabaseState databaseState(
   ActiveDatabase& database_handle,
   const std::shared_ptr<rhydb::Database>& database,
   const rhydb::config::QueryOptions& options,
   const std::string& request_id,
   const LapisTarget& target
) {
   // The schema differs per table, the result cache is shared by the tables of a database (its
   // keys name the table), so that its budget is per database however many tables it serves
   static PerDatabase<const LapisSchema> schemas;
   static PerDatabase<ResultCache> caches;
   const bool is_active = database_handle.getActiveDatabase() == database;
   const auto data_version = database->getDataVersionTimestamp().value;
   auto schema = schemas.get(database, is_active, target.table, [&] {
      SPDLOG_INFO(
         "LAPIS shim: schema of table '{}' read for data version {}", target.table, data_version
      );
      return std::make_shared<const LapisSchema>(
         introspectSchema(*database, options, request_id, target)
      );
   });
   auto cache = caches.get(database, is_active, "", [&] {
      const size_t cache_bytes = cacheBytes();
      SPDLOG_INFO(
         "LAPIS shim: result cache of {} bytes for data version {}", cache_bytes, data_version
      );
      return cache_bytes == 0 ? nullptr
                              : std::make_shared<ResultCache>(
                                   cache_bytes,
                                   ResultCache::DEFAULT_MAX_ENTRY_BYTES,
                                   16,
                                   "of data version " + data_version
                                );
   });
   return {.schema = std::move(schema), .cache = std::move(cache)};
}

}  // namespace

std::string resultCacheKey(
   const std::string& table,
   const LapisRequest& request,
   const std::string& accept,
   const std::string& query
) {
   std::string key = table + '\n' + std::string{endpointName(request.endpoint)} + '\n' +
                     request.data_format + '\n' + accept + '\n' + request.fasta_header_template +
                     '\n';
   for (const auto& field : request.fields) {
      key += field + ',';
   }
   key += '\n';
   for (const auto& name : request.sequence_names) {
      key += name + ',';
   }
   return key + '\n' + query;
}

namespace {

void addValue(Params& params, const std::string& key, std::optional<std::string> value) {
   for (auto& param : params) {
      if (param.key == key) {
         param.values.push_back(std::move(value));
         return;
      }
   }
   params.push_back({.key = key, .values = {std::move(value)}});
}

std::optional<std::string> jsonScalar(const nlohmann::json& value) {
   if (value.is_null()) {
      return std::nullopt;
   }
   if (value.is_string()) {
      return value.get<std::string>();
   }
   if (value.is_object()) {  // orderBy {"field": x, "type": y}
      const auto field = value.find("field");
      const auto type = value.find("type");
      if (
         field == value.end() || !field->is_string() || (type != value.end() && !type->is_string())
      ) {
         throw LapisBadRequest(
            "Objects are only allowed in orderBy and need a string \"field\" (and optional "
            "\"type\": \"ascending\" or \"descending\")"
         );
      }
      return field->get<std::string>() + ":" +
             (type == value.end() ? "ascending" : type->get<std::string>());
   }
   if (value.is_array()) {
      throw LapisBadRequest("Nested arrays are not allowed as values");
   }
   return value.dump();  // number or boolean
}

}  // namespace

Params paramsFromJson(const std::string& body) {
   // LAPIS request bodies are at most two levels deep (object -> list -> orderBy object)
   constexpr int MAX_DEPTH = 8;
   const nlohmann::json::parser_callback_t limit_depth =
      [](int depth, nlohmann::json::parse_event_t /*event*/, nlohmann::json& /*parsed*/) {
         if (depth > MAX_DEPTH) {
            throw LapisBadRequest("The request body is nested too deeply");
         }
         return true;
      };
   const auto json = nlohmann::json::parse(body, limit_depth, false);
   if (!json.is_object()) {
      throw LapisBadRequest("The request body must be a JSON object");
   }
   Params params;
   for (const auto& [key, value] : json.items()) {
      if (value.is_array()) {
         params.push_back({.key = key, .values = {}});
         for (const auto& item : value) {
            params.back().values.push_back(jsonScalar(item));
         }
      } else {
         params.push_back({.key = key, .values = {jsonScalar(value)}});
      }
   }
   return params;
}

namespace {

/// Within a catch block: an error response is impossible once the response is sent.
void rethrowIfSent(const Poco::Net::HTTPServerResponse& response) {
   if (response.sent()) {
      throw;
   }
}

std::string utcNow() {
   const std::time_t now = std::time(nullptr);
   std::tm utc{};
   gmtime_r(&now, &utc);
   std::array<char, 32> buffer{};
   const auto length = std::strftime(buffer.data(), buffer.size(), "%FT%T", &utc);
   return {buffer.data(), length};
}

}  // namespace

LapisHandler::LapisHandler(
   std::shared_ptr<ActiveDatabase> database_handle,
   rhydb::config::QueryOptions query_options,
   LapisTarget target,
   Endpoint endpoint,
   std::optional<std::string> route_sequence
)
    : database_handle(std::move(database_handle)),
      query_options(query_options),
      target(std::move(target)),
      endpoint(endpoint),
      route_sequence(std::move(route_sequence)) {}

std::optional<Endpoint> LapisHandler::endpointFromName(std::string_view name) {
   static const std::map<std::string_view, Endpoint> endpoints = {
      {"aggregated", Endpoint::AGGREGATED},
      {"details", Endpoint::DETAILS},
      {"nucleotideMutations", Endpoint::NUCLEOTIDE_MUTATIONS},
      {"aminoAcidMutations", Endpoint::AMINO_ACID_MUTATIONS},
      {"nucleotideInsertions", Endpoint::NUCLEOTIDE_INSERTIONS},
      {"aminoAcidInsertions", Endpoint::AMINO_ACID_INSERTIONS},
      {"alignedNucleotideSequences", Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES},
      {"unalignedNucleotideSequences", Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES},
      {"alignedAminoAcidSequences", Endpoint::ALIGNED_AMINO_ACID_SEQUENCES},
   };
   const auto iter = endpoints.find(name);
   return iter == endpoints.end() ? std::nullopt : std::optional{iter->second};
}

void LapisHandler::get(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   Params params;
   for (const auto& [key, value] : Poco::URI(request.getURI()).getQueryParameters()) {
      addValue(params, key, value);
   }
   handle(request, response, params);
}

void LapisHandler::post(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   Params params;
   try {
      if (request.getContentType().starts_with("application/x-www-form-urlencoded")) {
         // Loculus posts long accession lists as forms: lift Poco's defaults (100 fields,
         // 256 KiB per value), as LAPIS has no such limits
         Poco::Net::HTMLForm form;
         form.setFieldLimit(0);
         form.setValueLengthLimit(std::numeric_limits<std::size_t>::max());
         form.load(request, request.stream());
         for (const auto& [key, value] : form) {
            addValue(params, key, value);
         }
      } else {
         std::string body;
         Poco::StreamCopier::copyToString(request.stream(), body);
         params = paramsFromJson(body);
      }
   } catch (const LapisBadRequest& error) {
      const ResponseInfo info{.request_id = response.get("X-Request-Id"), .request_info = utcNow()};
      sendError(response, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, error.what(), info);
      return;
   }
   handle(request, response, params);
}

namespace {

/// The X-Lapis-Cache header: whether the payload came from the cache.
std::string_view cacheStatus(bool cacheable, const ResultCache::Lookup& cached) {
   if (!cacheable) {
      return "bypass";
   }
   return cached.entry != nullptr ? "hit" : "miss";
}

/// What a query result is written as, and where to.
struct ResultOutput {
   const LapisRequest& request;
   const LapisSchema& schema;
   const OutputFormat& format;
   std::ostream& body;
};

/// Runs the plan and writes its result. If this request computes a missing cache entry
/// (`cached.flight`), the payload is captured on the way and completes the flight.
void writeResult(
   rhydb::query_engine::QueryPlan& plan,
   const ResultOutput& output,
   ResultCache::Lookup& cached,
   const ResultCache* cache,
   std::chrono::steady_clock::time_point start
) {
   CapturingStream capture{output.body, cache != nullptr ? cache->maxEntryBytes() : 0};
   std::ostream& out = cached.flight ? capture : output.body;
   LapisWriter writer{output.request, output.schema, output.format, out};
   WriterSink sink{writer, *plan.results_schema};
   plan.executeAndWrite(sink, TIMEOUT_IN_SECONDS);
   writer.finish();
   // executeAndWrite returns normally when the client went away; the capture is then incomplete
   // and must not complete the flight
   if (!out) {
      throw std::runtime_error("Failed to write the complete response body");
   }
   if (cached.flight) {
      const std::chrono::duration<double> seconds = std::chrono::steady_clock::now() - start;
      cached.flight->complete(capture.captured(), seconds.count());
   }
}

}  // namespace

void LapisHandler::handle(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response,
   const Params& params
) {
   const auto database = database_handle->getActiveDatabase();
   const auto request_id = response.get("X-Request-Id");
   const auto data_version = database->getDataVersionTimestamp().value;
   ResponseInfo info{
      .data_version = data_version,
      .request_id = request_id,
      .request_info = target.instanceName() + " on " + request.getHost() + " at " + utcNow(),
      .rhydb_version = std::string(database->getDatabaseInfo().version),
   };

   try {
      rethrowInvalidQueryAsBadRequest([&] {
         const auto state =
            databaseState(*database_handle, database, query_options, request_id, target);
         const auto& schema = *state.schema;
         const std::string accept = request.has("Accept") ? request.get("Accept") : "";
         const RequestContext context{.route_sequence = route_sequence, .accept = accept};
         const auto lapis_request = parseRequest(endpoint, params, schema, context);
         const auto query = toSaneQl(lapis_request, schema);
         const bool cacheable = state.cache != nullptr && isCacheable(lapis_request);
         auto cached =
            cacheable
               ? state.cache->lookup(resultCacheKey(target.table, lapis_request, accept, query))
               : ResultCache::Lookup{};
         const auto start = std::chrono::steady_clock::now();
         std::optional<rhydb::query_engine::QueryPlan> plan;
         if (cached.entry == nullptr) {
            plan.emplace(planQuery(*database, query, query_options, request_id));
         }
         response.set("Lapis-Data-Version", data_version);
         const auto format = chooseOutput(lapis_request, accept);
         response.set("X-Lapis-Cache", std::string{cacheStatus(cacheable, cached)});
         // Nothing is sent before this point, so that an invalid request gets an error response.
         // A failure once the body was flushed to the client (after 50 ms) can only abort the
         // response (see ErrorRequestHandler): the price of sending results as they are produced.
         const auto encoding = setBodyHeaders(request, response, lapis_request, format);
         ResponseBodyStream network{request, response, RESPONSE_BUFFER_LIMIT};
         EncodingStream body{network, encoding};
         if (cached.entry != nullptr) {
            body << cached.entry->payload;
         } else {
            const ResultOutput output{
               .request = lapis_request,
               .schema = schema,
               .format = format,
               .body = body,
            };
            writeResult(*plan, output, cached, state.cache.get(), start);
         }
         body << responseSuffix(format, info);
         body.finish();
         network.finish();
      });
   } catch (const LapisNotFound&) {
      rethrowIfSent(response);
      sendNotFound(request, response, target.instanceName(), target.path_prefix);
   } catch (const LapisNotAcceptable& error) {
      rethrowIfSent(response);
      sendError(response, Poco::Net::HTTPResponse::HTTP_NOT_ACCEPTABLE, error.what(), info);
   } catch (const LapisBadRequest& error) {
      rethrowIfSent(response);
      sendError(response, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, error.what(), info);
   } catch (const BadRequest& error) {
      rethrowIfSent(response);
      sendError(response, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, error.what(), info);
   }
}

LapisMetaHandler::LapisMetaHandler(
   std::shared_ptr<ActiveDatabase> database_handle,
   rhydb::config::QueryOptions query_options,
   LapisTarget target,
   Kind kind,
   std::string column
)
    : database_handle(std::move(database_handle)),
      query_options(query_options),
      target(std::move(target)),
      kind(kind),
      column(std::move(column)) {}

namespace {

/// LAPIS serves `{lineage: {parents: [...], aliases: [...]}}` as JSON; RhyDB stores the YAML.
Json lineageDefinitionToJson(const std::string& yaml_text) {
   Json result = Json::object();
   for (const auto& entry : YAML::Load(yaml_text)) {
      Json lineage = Json::object();
      for (const auto* key : {"parents", "aliases"}) {
         if (
            entry.second && entry.second.IsMap() && entry.second[key] &&
            entry.second[key].IsSequence() && entry.second[key].size() > 0
         ) {  // LAPIS omits empty lists (NON_EMPTY)
            Json values = Json::array();
            for (const auto& value : entry.second[key]) {
               values.push_back(value.as<std::string>());
            }
            lineage[key] = values;
         }
      }
      result[entry.first.as<std::string>()] = lineage;
   }
   return result;
}

}  // namespace

void LapisMetaHandler::get(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   const auto database = database_handle->getActiveDatabase();
   const auto request_id = response.get("X-Request-Id");
   const auto data_version = database->getDataVersionTimestamp().value;
   const auto rhydb_version = std::string(database->getDatabaseInfo().version);
   const ResponseInfo info{
      .data_version = data_version,
      .request_id = request_id,
      .request_info = target.instanceName() + " on " + request.getHost() + " at " + utcNow(),
      .rhydb_version = rhydb_version,
   };
   response.set("Lapis-Data-Version", data_version);
   std::string body;
   switch (kind) {
      case Kind::INFO:
         response.setContentType("application/json");
         body = infoJson(info);
         break;
      case Kind::HEALTH: {
         Json health;
         health["components"]["livenessState"]["status"] = "UP";
         health["components"]["readinessState"]["status"] = "UP";
         health["components"]["rhydb"]["details"]["rhydbStatus"]["status"] = "UP";
         health["components"]["rhydb"]["details"]["dataVersion"] = data_version;
         health["components"]["rhydb"]["details"]["rhydbVersion"] = rhydb_version;
         health["components"]["rhydb"]["status"] = "UP";
         health["groups"] = {"liveness", "readiness"};
         health["status"] = "UP";
         response.setContentType("application/json");
         body = health.dump();
         break;
      }
      case Kind::LINEAGE_DEFINITION: {
         const auto rows = runQuery(
            *database,
            R"("lineage_definitions".filter("column_name" = )" +
               quoteString(
                  rhydb::initialize::Initializer::preprocessedName(
                     rhydb::schema::TableName{target.table}, column
                  )
               ) +
               R"().project({"definition"}))",
            query_options,
            request_id
         );
         if (rows.empty()) {
            sendError(
               response,
               Poco::Net::HTTPResponse::HTTP_BAD_REQUEST,
               "No lineage definition for column '" + column + "'",
               info
            );
            return;
         }
         const auto yaml_text = rows[0]["definition"].get<std::string>();
         const std::string accept = request.has("Accept") ? request.get("Accept") : "";
         if (accept.contains("yaml")) {
            response.setContentType("application/yaml");
            body = yaml_text;
         } else {
            response.setContentType("application/json");
            body = lineageDefinitionToJson(yaml_text).dump();
         }
         break;
      }
   }
   response.sendBuffer(body.data(), body.size());
}

LapisNotFoundHandler::LapisNotFoundHandler(LapisTarget target)
    : target(std::move(target)) {}

void LapisNotFoundHandler::handleRequest(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   sendNotFound(request, response, target.instanceName(), target.path_prefix);
}

}  // namespace rhydb_app::lapis
