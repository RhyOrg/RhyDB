#include "request_handler_factory.h"

#include <map>
#include <string>
#include <utility>

#include <Poco/Net/HTTPRequestHandler.h>
#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/URI.h>

#include "admin_query_handler.h"
#include "cors_handler.h"
#include "error_request_handler.h"
#include "health_handler.h"
#include "info_handler.h"
#include "lapis/lapis_handler.h"
#include "lapis/lapis_openapi.h"
#include "lineage_definition_handler.h"
#include "logging_request_handler.h"
#include "not_found_handler.h"
#include "query_handler.h"
#include "request_id_handler.h"

namespace rhydb_app {

namespace {

/// Answers 503 (through the ErrorRequestHandler) while no database is loaded.
class UninitializedDatabaseHandler : public Poco::Net::HTTPRequestHandler {
  public:
   void handleRequest(
      Poco::Net::HTTPServerRequest& /*request*/,
      Poco::Net::HTTPServerResponse& /*response*/
   ) override {
      throw UninitializedDatabaseException();
   }
};

}  // namespace

RhyDBRequestHandlerFactory::RhyDBRequestHandlerFactory(
   rhydb::config::RuntimeConfig runtime_config,
   std::optional<CorsPolicy> cors_policy,
   std::shared_ptr<ActiveDatabase> database_handle
)
    : runtime_config(std::move(runtime_config)),
      cors_policy(std::move(cors_policy)),
      database_handle(std::move(database_handle)) {}

Poco::Net::HTTPRequestHandler* RhyDBRequestHandlerFactory::createRequestHandler(
   const Poco::Net::HTTPServerRequest& request
) {
   std::unique_ptr<Poco::Net::HTTPRequestHandler> handler = std::make_unique<ErrorRequestHandler>(
      routeRequest(Poco::URI(request.getURI())), runtime_config
   );

   // CORS is an optional middleware: it is only inserted when a policy is configured.
   if (cors_policy.has_value()) {
      handler = std::make_unique<CorsHandler>(std::move(handler), cors_policy.value());
   }

   handler = std::make_unique<LoggingRequestHandler>(std::move(handler));

   return new RequestIdHandler(std::move(handler));
}

std::unique_ptr<Poco::Net::HTTPRequestHandler> RhyDBRequestHandlerFactory::routeRequest(
   const Poco::URI& uri
) {
   const std::string_view path = uri.getPath();
   std::vector<std::string> segments;
   uri.getPathSegments(segments);

   if (path == "/health") {
      return std::make_unique<HealthHandler>();
   }
   if (path == "/info") {
      return std::make_unique<InfoHandler>(database_handle);
   }
   if (segments.size() == 2 && segments.at(0) == "lineageDefinition") {
      return std::make_unique<LineageDefinitionHandler>(database_handle, segments.at(1));
   }
   if (auto handler = routeLapisRequest(path, segments, lapis::LapisTarget::unprefixed())) {
      return handler;
   }
   if (path == "/query") {
      return std::make_unique<QueryHandler>(database_handle, runtime_config.query_options);
   }
   // opt-in write-enabled admin endpoint
   if (path == "/admin/query" && runtime_config.api_options.allow_admin_endpoint) {
      return std::make_unique<AdminQueryHandler>(
         database_handle,
         runtime_config.query_options,
         runtime_config.data_directory,
         admin_write_mutex
      );
   }
   // `/<table>/...`: the LAPIS API of a user table of the database
   if (auto handler = routeTablePrefixRequest(path, segments)) {
      return handler;
   }
   // Unknown paths below a LAPIS `sample/` API (unprefixed or below a table prefix) get a
   // LAPIS-style 404, all others RhyDB's own.
   const bool lapis_shaped = (!segments.empty() && segments.at(0) == "sample") ||
                             (segments.size() > 1 && segments.at(1) == "sample");
   if (lapis_shaped) {
      return std::make_unique<lapis::LapisNotFoundHandler>();
   }
   return std::make_unique<NotFoundHandler>();
}

std::unique_ptr<Poco::Net::HTTPRequestHandler> RhyDBRequestHandlerFactory::routeTablePrefixRequest(
   std::string_view path,
   const std::vector<std::string>& segments
) {
   if (segments.empty()) {
      return nullptr;
   }
   const auto& table = segments.front();
   auto target = lapis::LapisTarget::forTable(table);
   std::string rest = std::string{path}.substr(1 + table.size());
   if (rest.empty()) {
      rest = "/";
   }
   const std::vector<std::string> rest_segments(segments.begin() + 1, segments.end());
   std::shared_ptr<rhydb::Database> database;
   try {
      database = database_handle->getActiveDatabase();
   } catch (const UninitializedDatabaseException&) {
      // which tables exist is unknown yet: answer the LAPIS routes below a prefix with 503
      if (rest != "/" && routeLapisRequest(rest, rest_segments, target)) {
         return std::make_unique<UninitializedDatabaseHandler>();
      }
   }
   if (database && lapis::isLapisTable(*database, table, runtime_config.query_options)) {
      if (auto handler = routeLapisRequest(rest, rest_segments, target)) {
         return handler;
      }
      return std::make_unique<lapis::LapisNotFoundHandler>(std::move(target));
   }
   return nullptr;
}

std::unique_ptr<Poco::Net::HTTPRequestHandler> RhyDBRequestHandlerFactory::routeLapisRequest(
   std::string_view path,
   const std::vector<std::string>& segments,
   const lapis::LapisTarget& target
) {
   static const std::map<std::string, lapis::LapisDocsHandler::Kind, std::less<>> docs = {
      {"/", lapis::LapisDocsHandler::Kind::LANDING_PAGE},
      {"/api-docs", lapis::LapisDocsHandler::Kind::API_DOCS_JSON},
      {"/api-docs.yaml", lapis::LapisDocsHandler::Kind::API_DOCS_YAML},
      {"/swagger-ui/index.html", lapis::LapisDocsHandler::Kind::SWAGGER_UI},
   };
   if (const auto doc = docs.find(path); doc != docs.end()) {
      return std::make_unique<lapis::LapisDocsHandler>(
         database_handle, runtime_config.query_options, target, doc->second
      );
   }
   if (path == "/sample/info" || path == "/actuator/health") {
      return std::make_unique<lapis::LapisMetaHandler>(
         database_handle,
         runtime_config.query_options,
         target,
         path == "/sample/info" ? lapis::LapisMetaHandler::Kind::INFO
                                : lapis::LapisMetaHandler::Kind::HEALTH
      );
   }
   if (
      segments.size() == 3 && segments.at(0) == "sample" && segments.at(1) == "lineageDefinition"
   ) {
      return std::make_unique<lapis::LapisMetaHandler>(
         database_handle,
         runtime_config.query_options,
         target,
         lapis::LapisMetaHandler::Kind::LINEAGE_DEFINITION,
         segments.at(2)
      );
   }
   if ((segments.size() == 2 || segments.size() == 3) && segments.at(0) == "sample") {
      const auto endpoint = lapis::LapisHandler::endpointFromName(segments.at(1));
      if (endpoint && (segments.size() == 2 || lapis::isSequencesEndpoint(*endpoint))) {
         return std::make_unique<lapis::LapisHandler>(
            database_handle,
            runtime_config.query_options,
            target,
            *endpoint,
            segments.size() == 3 ? std::optional{segments.at(2)} : std::nullopt
         );
      }
   }
   return nullptr;
}

}  // namespace rhydb_app
