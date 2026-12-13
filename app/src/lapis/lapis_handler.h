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

/// The table a LAPIS request reads and the path prefix it was routed under. The shim serves the
/// table `data` under unprefixed paths (`/sample/...`) and every user table `<table>` under
/// `/<table>/sample/...`, so that one RhyDB instance serves the LAPIS APIs of several tables.
struct LapisTarget {
   std::string table = "data";
   std::string path_prefix;  // "" or "/<table>"
   /// The LAPIS database config (metadata order, instance name), if any: env
   /// LAPIS_SHIM_DATABASE_CONFIG for unprefixed paths,
   /// `$LAPIS_SHIM_DATABASE_CONFIG_DIR/<table>/database_config.yaml` for prefixed ones.
   std::optional<std::string> database_config;

   static LapisTarget unprefixed();
   static LapisTarget forTable(const std::string& table);

   /// `schema.instanceName` of the database config, else "rhydb".
   [[nodiscard]] std::string instanceName() const;
};

/// Whether `table` is a table of `database` that the shim serves under `/<table>/...`: any table
/// but the built-in ones and the lineage tables that preprocessing creates.
bool isLapisTable(
   rhydb::Database& database,
   const std::string& table,
   const rhydb::config::QueryOptions& options
);

/// Serves LAPIS' `/sample/<endpoint>` (GET and POST) directly from the active database.
class LapisHandler : public RestResource {
   std::shared_ptr<ActiveDatabase> database_handle;
   rhydb::config::QueryOptions query_options;
   LapisTarget target;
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
      LapisTarget target,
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
   LapisTarget target;
   Kind kind;
   std::string column;

  public:
   LapisMetaHandler(
      std::shared_ptr<ActiveDatabase> database_handle,
      rhydb::config::QueryOptions query_options,
      LapisTarget target,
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
   LapisTarget target;

  public:
   explicit LapisNotFoundHandler(LapisTarget target = LapisTarget::unprefixed());

   void handleRequest(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
};

/// Metadata fields, sequences and primary key of the target table, read from the loaded database.
LapisSchema introspectSchema(
   rhydb::Database& database,
   const rhydb::config::QueryOptions& options,
   const std::string& request_id,
   const LapisTarget& target = LapisTarget::unprefixed()
);

/// The key of a response payload in the result cache, which the tables of a database share:
/// the table and everything that determines the payload, i.e. the query and the request
/// properties that select the output format. Compression is applied per response, so it is not
/// part of the key.
std::string resultCacheKey(
   const std::string& table,
   const LapisRequest& request,
   const std::string& accept,
   const std::string& query
);

/// Request parameters from a JSON POST body.
Params paramsFromJson(const std::string& body);

}  // namespace rhydb_app::lapis
