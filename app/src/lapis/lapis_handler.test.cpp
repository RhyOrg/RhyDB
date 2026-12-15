#include "lapis/lapis_handler.h"

#include <map>
#include <memory>
#include <optional>
#include <sstream>
#include <string>

#include <Poco/Net/HTTPRequestHandler.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include <rhydb/config/runtime_config.h>
#include <rhydb/database.h>
#include <rhydb/schema/database_schema.h>
#include <rhydb/storage/column/string_column.h>

#include "active_database.h"
#include "manual_poco_mocks.test.h"
#include "request_handler_factory.h"

using rhydb_app::lapis::Endpoint;
using rhydb_app::lapis::LapisBadRequest;
using rhydb_app::lapis::LapisRequest;
using rhydb_app::lapis::paramsFromJson;
using rhydb_app::lapis::resultCacheKey;

TEST(LapisHandler, paramsFromJsonReadsScalarsListsAndOrderByObjects) {
   const auto params = paramsFromJson(
      R"({"country": ["A", null], "age": 5, "orderBy": [{"field": "age", "type": "descending"}, "date"]})"
   );
   ASSERT_EQ(params.size(), 3);  // keys in sorted order
   EXPECT_EQ(params[0].values[0], "5");
   EXPECT_EQ(params[1].values.size(), 2);
   EXPECT_FALSE(params[1].values[1].has_value());
   EXPECT_EQ(params[2].values[0], "age:descending");
   EXPECT_EQ(params[2].values[1], "date");
}

TEST(LapisHandler, paramsFromJsonRejectsMalformedValues) {
   EXPECT_THROW(paramsFromJson(R"({"orderBy": [{"field": 1}]})"), LapisBadRequest);
   EXPECT_THROW(paramsFromJson(R"({"orderBy": [{"field": "a", "type": 2}]})"), LapisBadRequest);
   EXPECT_THROW(paramsFromJson(R"({"orderBy": [{}]})"), LapisBadRequest);
   EXPECT_THROW(paramsFromJson(R"({"country": [["A"]]})"), LapisBadRequest);
   EXPECT_THROW(paramsFromJson("[1]"), LapisBadRequest);
   EXPECT_THROW(paramsFromJson("{"), LapisBadRequest);
}

TEST(LapisHandler, paramsFromJsonBoundsNesting) {
   const std::string deep = R"({"a":)" + std::string(100000, '[') + std::string(100000, ']') + "}";
   EXPECT_THROW(paramsFromJson(deep), LapisBadRequest);
   const std::string deep_object =
      R"({"orderBy":[)" + std::string(50000, '{') + std::string(50000, '}') + "]}";
   EXPECT_THROW(paramsFromJson(deep_object), LapisBadRequest);
}

TEST(LapisHandler, resultCacheKeyNamesTheTable) {
   const LapisRequest request{.endpoint = Endpoint::AGGREGATED};
   const std::string query = R"("data".filter(true).group(by:={}, aggs:={"count":=count()}))";
   EXPECT_NE(
      resultCacheKey("data", request, "", query), resultCacheKey("cchf", request, "", query)
   );
   EXPECT_EQ(
      resultCacheKey("cchf", request, "", query), resultCacheKey("cchf", request, "", query)
   );
}

namespace {

using rhydb::schema::ColumnIdentifier;
using rhydb::schema::DataType;
using rhydb::schema::TableName;
using rhydb::schema::TableSchema;
using rhydb::storage::column::ColumnMetadata;
using rhydb::storage::column::StringColumnMetadata;

std::shared_ptr<TableSchema> makeSchema(
   const std::string& key_name,
   const std::string& other_name
) {
   const ColumnIdentifier key{.name = key_name, .type = DataType::STRING};
   const ColumnIdentifier other{.name = other_name, .type = DataType::STRING};
   std::map<ColumnIdentifier, std::shared_ptr<ColumnMetadata>> column_metadata{
      {key, std::make_shared<StringColumnMetadata>(key.name)},
      {other, std::make_shared<StringColumnMetadata>(other.name)},
   };
   return std::make_shared<TableSchema>(std::move(column_metadata), key);
}

/// `data` with 3 rows (key, country) and `ebola-sudan` with 1 row (accession, host): tables of the
/// same database whose schemas and results differ.
std::shared_ptr<rhydb_app::ActiveDatabase> makeTwoTableDatabase() {
   rhydb::Database database;
   database.createTable(TableName{"data"}, makeSchema("key", "country"));
   database.createTable(TableName{"ebola-sudan"}, makeSchema("accession", "host"));
   std::stringstream data_rows;
   data_rows << R"({"key":"a","country":"CH"})" << "\n"
             << R"({"key":"b","country":"US"})" << "\n"
             << R"({"key":"c","country":"CH"})" << "\n";
   database.appendData(TableName{"data"}, data_rows);
   std::stringstream ebola_rows;
   ebola_rows << R"({"accession":"E1","host":"Homo sapiens"})" << "\n";
   database.appendData(TableName{"ebola-sudan"}, ebola_rows);
   auto handle = std::make_shared<rhydb_app::ActiveDatabase>();
   handle->setActiveDatabase(std::move(database));
   return handle;
}

struct Answer {
   std::string body;
   std::string cache;  // X-Lapis-Cache
   Poco::Net::HTTPResponse::HTTPStatus status;
};

Answer get(
   const std::shared_ptr<rhydb_app::ActiveDatabase>& handle,
   const std::string& uri,
   const std::optional<std::string>& accept_encoding = std::nullopt
) {
   rhydb_app::test::MockResponse response;
   rhydb_app::test::MockRequest request(response);
   request.setMethod("GET");
   request.setURI(uri);
   request.setHost("localhost");
   if (accept_encoding) {
      request.set("Accept-Encoding", *accept_encoding);
   }
   rhydb_app::RhyDBRequestHandlerFactory factory{
      rhydb::config::RuntimeConfig::withDefaults(), std::nullopt, handle
   };
   const std::unique_ptr<Poco::Net::HTTPRequestHandler> handler{
      factory.createRequestHandler(request)
   };
   handler->handleRequest(request, response);
   return {
      .body = response.out_stream.str(),
      .cache = response.has("X-Lapis-Cache") ? response.get("X-Lapis-Cache") : "",
      .status = response.getStatus(),
   };
}

nlohmann::json dataOf(const Answer& answer) {
   return nlohmann::json::parse(answer.body).at("data");
}

}  // namespace

// The schema and the cached payloads are kept per loaded database: a table must never get those
// of another table of the same database, however requests to the tables alternate.
// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(LapisHandler, servesEachTableItsOwnSchemaAndCachedResults) {
   const auto handle = makeTwoTableDatabase();
   for (int round = 0; round < 3; ++round) {
      const std::string expected_cache = round == 0 ? "miss" : "hit";

      const auto data_count = get(handle, "/sample/aggregated");
      EXPECT_EQ(data_count.cache, expected_cache);
      EXPECT_EQ(dataOf(data_count), nlohmann::json::parse(R"([{"count":3}])"));

      const auto ebola_count = get(handle, "/ebola-sudan/sample/aggregated");
      EXPECT_EQ(ebola_count.cache, expected_cache);
      EXPECT_EQ(dataOf(ebola_count), nlohmann::json::parse(R"([{"count":1}])"));

      const auto data_details = get(handle, "/sample/details?country=CH&orderBy=key");
      EXPECT_EQ(data_details.cache, expected_cache);
      EXPECT_EQ(
         dataOf(data_details),
         nlohmann::json::parse(R"([{"key":"a","country":"CH"},{"key":"c","country":"CH"}])")
      );

      const auto ebola_details = get(handle, "/ebola-sudan/sample/details");
      EXPECT_EQ(ebola_details.cache, expected_cache);
      EXPECT_EQ(
         dataOf(ebola_details),
         nlohmann::json::parse(R"([{"accession":"E1","host":"Homo sapiens"}])")
      );

      // A field of the other table is unknown here, not answered from the other table's schema
      EXPECT_EQ(
         get(handle, "/ebola-sudan/sample/aggregated?country=CH").status,
         Poco::Net::HTTPResponse::HTTP_BAD_REQUEST
      );
      EXPECT_EQ(
         get(handle, "/sample/aggregated?host=Homo%20sapiens").status,
         Poco::Net::HTTPResponse::HTTP_BAD_REQUEST
      );
   }
}

TEST(LapisHandler, compressesCachedResultsPerResponse) {
   const auto handle = makeTwoTableDatabase();
   const auto plain = get(handle, "/ebola-sudan/sample/details?dataFormat=csv");
   EXPECT_EQ(plain.cache, "miss");
   EXPECT_EQ(plain.body, "accession,host\nE1,Homo sapiens\n");
   // The same result, compressed from the cache
   const auto gzipped = get(handle, "/ebola-sudan/sample/details?dataFormat=csv", "gzip");
   EXPECT_EQ(gzipped.cache, "hit");
   ASSERT_GE(gzipped.body.size(), 2);
   EXPECT_EQ(static_cast<unsigned char>(gzipped.body[0]), 0x1f);
   EXPECT_EQ(static_cast<unsigned char>(gzipped.body[1]), 0x8b);
   const auto zstd = get(handle, "/sample/details?dataFormat=csv&compression=zstd");
   EXPECT_EQ(zstd.cache, "miss");
   ASSERT_GE(zstd.body.size(), 4);
   EXPECT_EQ(zstd.body.substr(0, 4), std::string("\x28\xb5\x2f\xfd"));
}
