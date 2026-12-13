#pragma once

#include <memory>
#include <optional>
#include <string>

#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>

#include <rhydb/config/runtime_config.h>

#include "active_database.h"
#include "lapis/lapis_query.h"
#include "rest_resource.h"

namespace rhydb_app::lapis {

/// Serves LAPIS' `/sample/<endpoint>` (GET and POST) directly from the active database.
class LapisHandler : public RestResource {
   std::shared_ptr<ActiveDatabase> database_handle;
   rhydb::config::QueryOptions query_options;
   Endpoint endpoint;
   std::optional<std::string> route_sequence;

   void handle(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response,
      const Params& params
   );

  public:
   LapisHandler(
      std::shared_ptr<ActiveDatabase> database_handle,
      rhydb::config::QueryOptions query_options,
      Endpoint endpoint,
      std::optional<std::string> route_sequence = std::nullopt
   );

   /// The endpoint for a `/sample/<name>` path segment, if the shim serves it.
   static std::optional<Endpoint> endpointFromName(std::string_view name);

   void get(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
   void post(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
};

/// `GET /sample/info` (LAPIS info object), `GET /actuator/health` (Spring-style status, for the
/// Loculus probes) and `GET /sample/lineageDefinition/<column>` (JSON, or YAML on request).
class LapisMetaHandler : public RestResource {
  public:
   enum class Kind { INFO, HEALTH, LINEAGE_DEFINITION };

  private:
   std::shared_ptr<ActiveDatabase> database_handle;
   rhydb::config::QueryOptions query_options;
   Kind kind;
   std::string column;

  public:
   LapisMetaHandler(
      std::shared_ptr<ActiveDatabase> database_handle,
      rhydb::config::QueryOptions query_options,
      Kind kind,
      std::string column = ""
   );

   void get(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
};

/// Unknown URLs, answered like LAPIS (HTML page or problem+json).
class LapisNotFoundHandler : public Poco::Net::HTTPRequestHandler {
  public:
   void handleRequest(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
};

/// Metadata fields, sequences and primary key, read from the loaded database.
LapisSchema introspectSchema(
   rhydb::Database& database,
   const rhydb::config::QueryOptions& options,
   const std::string& request_id
);

/// Request parameters from a JSON POST body.
Params paramsFromJson(const std::string& body);

/// The LAPIS instance name: `schema.instanceName` of the optional LAPIS database config
/// (env LAPIS_SHIM_DATABASE_CONFIG), else "rhydb".
std::string instanceName();

}  // namespace rhydb_app::lapis
