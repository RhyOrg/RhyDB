#include "lapis/lapis_handler.h"

#include <algorithm>
#include <cstdlib>
#include <ctime>
#include <limits>
#include <map>
#include <set>
#include <sstream>
#include <utility>
#include <variant>

#include <Poco/Net/HTMLForm.h>
#include <Poco/StreamCopier.h>
#include <Poco/URI.h>
#include <spdlog/spdlog.h>
#include <yaml-cpp/yaml.h>
#include <nlohmann/json.hpp>

#include <rhydb/query_engine/command/write_command.h>
#include <rhydb/query_engine/exec_node/ndjson_sink.h>
#include <rhydb/query_engine/planner.h>

#include "bad_request.h"
#include "lapis/lapis_output.h"
#include "lapis/per_database.h"
#include "query_response.h"

namespace rhydb_app::lapis {

using Json = nlohmann::ordered_json;

namespace {

const uint64_t TIMEOUT_IN_SECONDS = 120;

std::vector<Json> runQuery(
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
   auto plan = rhydb::query_engine::Planner::planQuery(
      std::move(*query_node), database.tables, query_options, request_id
   );
   std::ostringstream ndjson;
   rhydb::query_engine::exec_node::NdjsonSink sink{&ndjson, plan.results_schema};
   plan.executeAndWrite(sink, TIMEOUT_IN_SECONDS);

   std::vector<Json> rows;
   std::istringstream lines(ndjson.str());
   for (std::string line; std::getline(lines, line);) {
      if (!line.empty()) {
         rows.push_back(Json::parse(line));
      }
   }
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
   const std::string& request_id
) {
   LapisSchema schema;
   for (const auto& row : runQuery(
           database, R"("reference_genomes".project({"name", "type"}))", options, request_id
        )) {
      (row["type"] == "nucleotide" ? schema.nucleotide_sequences : schema.genes)
         .push_back(row["name"].get<std::string>());
   }
   std::set<std::string> sequence_columns(schema.genes.begin(), schema.genes.end());
   for (const auto& name : schema.nucleotide_sequences) {
      sequence_columns.insert(name);
      sequence_columns.insert("unaligned_" + name);
   }
   std::set<std::string> lineage_columns;
   for (const auto& row : runQuery(
           database, R"("lineage_definitions".project({"column_name"}))", options, request_id
        )) {
      lineage_columns.insert(row["column_name"].get<std::string>());
   }
   for (const auto& row : runQuery(database, R"("data".schema())", options, request_id)) {
      const auto name = row["fieldName"].get<std::string>();
      const auto type = fieldType(row["type"].get<std::string>());
      if (sequence_columns.contains(name) || !type) {
         continue;
      }
      schema.metadata.push_back({name, *type, lineage_columns.contains(name)});
   }
   if (const char* config_path = std::getenv("LAPIS_SHIM_DATABASE_CONFIG")) {
      orderLikeConfig(schema.metadata, config_path);
   }
   const auto& table_schema = database.schema.tables.at(rhydb::schema::TableName{schema.table});
   if (table_schema->primary_key) {
      schema.primary_key = table_schema->primary_key->name;
   }
   return schema;
}

namespace {

/// What the shim derives from a loaded database once, instead of on every request.
struct DatabaseState {
   LapisSchema schema;
};

std::shared_ptr<const DatabaseState> databaseState(
   ActiveDatabase& database_handle,
   const std::shared_ptr<rhydb::Database>& database,
   const rhydb::config::QueryOptions& options,
   const std::string& request_id
) {
   static PerDatabase<const DatabaseState> states;
   const bool is_active = database_handle.getActiveDatabase() == database;
   return states.get(database, is_active, [&] {
      return std::make_shared<const DatabaseState>(
         DatabaseState{.schema = introspectSchema(*database, options, request_id)}
      );
   });
}

void addValue(Params& params, const std::string& key, std::optional<std::string> value) {
   for (auto& param : params) {
      if (param.key == key) {
         param.values.push_back(std::move(value));
         return;
      }
   }
   params.push_back({key, {std::move(value)}});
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
         params.push_back({key, {}});
         for (const auto& item : value) {
            params.back().values.push_back(jsonScalar(item));
         }
      } else {
         params.push_back({key, {jsonScalar(value)}});
      }
   }
   return params;
}

namespace {

std::string utcNow() {
   const std::time_t now = std::time(nullptr);
   std::tm utc{};
   gmtime_r(&now, &utc);
   char buffer[32];
   std::strftime(buffer, sizeof(buffer), "%FT%T", &utc);
   return buffer;
}

}  // namespace

LapisHandler::LapisHandler(
   std::shared_ptr<ActiveDatabase> database_handle,
   rhydb::config::QueryOptions query_options,
   Endpoint endpoint,
   std::optional<std::string> route_sequence
)
    : database_handle(std::move(database_handle)),
      query_options(query_options),
      endpoint(endpoint),
      route_sequence(std::move(route_sequence)) {}

std::optional<Endpoint> LapisHandler::endpointFromName(std::string_view name) {
   static const std::map<std::string_view, Endpoint> ENDPOINTS = {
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
   const auto iter = ENDPOINTS.find(name);
   return iter == ENDPOINTS.end() ? std::nullopt : std::optional{iter->second};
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
      .request_info = instanceName() + " on " + request.getHost() + " at " + utcNow(),
      .rhydb_version = std::string(database->getDatabaseInfo().version),
   };

   try {
      std::vector<Json> rows;
      LapisRequest lapis_request;
      std::shared_ptr<const DatabaseState> state;
      rethrowInvalidQueryAsBadRequest([&] {
         state = databaseState(*database_handle, database, query_options, request_id);
         const auto& schema = state->schema;
         const RequestContext context{
            .route_sequence = route_sequence,
            .accept = request.has("Accept") ? request.get("Accept") : "",
         };
         lapis_request = parseRequest(endpoint, params, schema, context);
         rows = runQuery(*database, toSaneQl(lapis_request, schema), query_options, request_id);
      });
      response.set("Lapis-Data-Version", data_version);
      if (isSequencesEndpoint(endpoint)) {
         sendSequences(request, response, lapis_request, rows);
      } else {
         const auto table = toLapisTable(lapis_request, state->schema, std::move(rows));
         sendTable(request, response, lapis_request, table, info);
      }
   } catch (const LapisNotFound&) {
      sendNotFound(request, response, instanceName());
   } catch (const LapisNotAcceptable& error) {
      sendError(response, Poco::Net::HTTPResponse::HTTP_NOT_ACCEPTABLE, error.what(), info);
   } catch (const LapisBadRequest& error) {
      sendError(response, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, error.what(), info);
   } catch (const BadRequest& error) {
      sendError(response, Poco::Net::HTTPResponse::HTTP_BAD_REQUEST, error.what(), info);
   }
}

LapisMetaHandler::LapisMetaHandler(
   std::shared_ptr<ActiveDatabase> database_handle,
   rhydb::config::QueryOptions query_options,
   Kind kind,
   std::string column
)
    : database_handle(std::move(database_handle)),
      query_options(query_options),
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
      .request_info = instanceName() + " on " + request.getHost() + " at " + utcNow(),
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
            R"("lineage_definitions".filter("column_name" = )" + quoteString(column) +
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

std::string instanceName() {
   const char* config_path = std::getenv("LAPIS_SHIM_DATABASE_CONFIG");
   if (config_path == nullptr) {
      return "rhydb";
   }
   // The environment does not change while the process runs, so read the config once
   static const std::string name = [&] {
      const auto node = YAML::LoadFile(config_path)["schema"]["instanceName"];
      return node ? node.as<std::string>() : "rhydb";
   }();
   return name;
}

void LapisNotFoundHandler::handleRequest(
   Poco::Net::HTTPServerRequest& request,
   Poco::Net::HTTPServerResponse& response
) {
   sendNotFound(request, response, instanceName());
}

}  // namespace rhydb_app::lapis
