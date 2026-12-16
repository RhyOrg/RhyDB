#include "lapis/lapis_handler.h"

#include <string>

#include <gtest/gtest.h>

using rhydb_app::lapis::LapisBadRequest;
using rhydb_app::lapis::paramsFromJson;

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
