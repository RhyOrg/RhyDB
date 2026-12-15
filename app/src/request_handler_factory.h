#pragma once

#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <Poco/Net/HTTPRequestHandler.h>
#include <Poco/Net/HTTPRequestHandlerFactory.h>
#include <Poco/Net/HTTPServerRequest.h>
#include <Poco/URI.h>

#include <rhydb/config/runtime_config.h>

#include "active_database.h"
#include "cors_policy.h"
#include "error_request_handler.h"
#include "lapis/lapis_handler.h"

namespace rhydb_app {

class RhyDBRequestHandlerFactory : public Poco::Net::HTTPRequestHandlerFactory {
   const rhydb::config::RuntimeConfig runtime_config;
   const std::optional<CorsPolicy> cors_policy;
   std::shared_ptr<ActiveDatabase> database_handle;
   std::shared_ptr<std::mutex> admin_write_mutex = std::make_shared<std::mutex>();

  public:
   RhyDBRequestHandlerFactory(
      rhydb::config::RuntimeConfig runtime_config,
      std::optional<CorsPolicy> cors_policy,
      std::shared_ptr<ActiveDatabase> database_handle
   );

   Poco::Net::HTTPRequestHandler* createRequestHandler(
      const Poco::Net::HTTPServerRequest& request
   ) override;

   std::unique_ptr<Poco::Net::HTTPRequestHandler> routeRequest(const Poco::URI& uri);

  private:
   /// The handler for `/<table>/...` if `table` is a user table of the database, else nullptr.
   std::unique_ptr<Poco::Net::HTTPRequestHandler> routeTablePrefixRequest(
      std::string_view path,
      const std::vector<std::string>& segments
   );

   /// The LAPIS shim handler for `path` (without the table prefix) and its segments, if any.
   std::unique_ptr<Poco::Net::HTTPRequestHandler> routeLapisRequest(
      std::string_view path,
      const std::vector<std::string>& segments,
      const lapis::LapisTarget& target
   );
};

}  // namespace rhydb_app
