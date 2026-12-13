#include "lapis/lapis_output.h"

#include <gtest/gtest.h>

using rhydb_app::lapis::LapisTable;
using Json = nlohmann::ordered_json;

TEST(LapisOutput, csvQuotesLikeCommonsCsv) {
   const LapisTable table{
      .columns = {"a", "b"},
      .rows = {
         Json{{"a", "x,y"}, {"b", nullptr}},
         Json{{"a", ""}, {"b", "#c"}},
         Json{{"a", "q\""}, {"b", 1}}
      },
   };
   EXPECT_EQ(
      rhydb_app::lapis::toDelimited(table, ',', true), "a,b\n\"x,y\",\n\"\",\"#c\"\n\"q\"\"\",1\n"
   );
   EXPECT_EQ(
      rhydb_app::lapis::toDelimited(LapisTable{{"a"}, {Json{{"a", "x\ty\nz"}}}}, '\t', false, true),
      "x\\ty\\nz\n"
   );
}

TEST(LapisOutput, fastaHeaderTemplate) {
   const Json row{{"primaryKey", "k1"}, {"country", nullptr}, {"S", "MFV"}};
   EXPECT_EQ(
      rhydb_app::lapis::fillFastaHeader("{primaryKey}|{Country}|{.gene}", row, "S"), "k1||S"
   );
}
