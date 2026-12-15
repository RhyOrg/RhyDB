#pragma once

#include <memory>
#include <string>

#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/Net/HTTPServerResponse.h>
#include <nlohmann/json.hpp>

#include <rhydb/config/runtime_config.h>

#include "active_database.h"
#include "lapis/lapis_handler.h"
#include "lapis/lapis_query.h"
#include "rest_resource.h"

namespace rhydb_app::lapis {

/// OpenAPI 3.1 spec of the endpoints the shim serves, generated from the database schema. Tags,
/// operationIds and component names follow LAPIS' springdoc output, so clients generated from
/// either spec have the same API.
nlohmann::ordered_json buildOpenApi(
   const LapisSchema& schema,
   const std::string& server_url,
   const std::string& instance_name = "rhydb"
);

/// `/api-docs`, `/api-docs.yaml`, `/swagger-ui/index.html` and the landing page `/`, each also
/// under a `/<table>` prefix.
class LapisDocsHandler : public RestResource {
  public:
   enum class Kind { API_DOCS_JSON, API_DOCS_YAML, SWAGGER_UI, LANDING_PAGE };

  private:
   std::shared_ptr<ActiveDatabase> database_handle;
   rhydb::config::QueryOptions query_options;
   LapisTarget target;
   Kind kind;

  public:
   LapisDocsHandler(
      std::shared_ptr<ActiveDatabase> database_handle,
      rhydb::config::QueryOptions query_options,
      LapisTarget target,
      Kind kind
   );

   void get(
      Poco::Net::HTTPServerRequest& request,
      Poco::Net::HTTPServerResponse& response
   ) override;
};

}  // namespace rhydb_app::lapis
