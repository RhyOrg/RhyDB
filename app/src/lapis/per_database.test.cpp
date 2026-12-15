#include "lapis/per_database.h"

#include <memory>
#include <string>

#include <gtest/gtest.h>

using rhydb_app::lapis::PerDatabase;

TEST(PerDatabase, buildsTheValueOncePerDatabase) {
   PerDatabase<int> states;
   int builds = 0;
   auto make = [&] { return std::make_shared<int>(++builds); };
   const auto first = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(first, true, "data", make), 1);
   EXPECT_EQ(*states.get(first, true, "data", make), 1);
   EXPECT_EQ(builds, 1);
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(PerDatabase, keepsAValueOfItsOwnPerKey) {
   PerDatabase<std::string> states;
   int builds = 0;
   auto make_for = [&](const std::string& table) {
      return [&builds, table] {
         ++builds;
         return std::make_shared<std::string>(table);
      };
   };
   const auto database = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(database, true, "data", make_for("data")), "data");
   EXPECT_EQ(*states.get(database, true, "cchf", make_for("cchf")), "cchf");
   EXPECT_EQ(*states.get(database, true, "ebola-sudan", make_for("ebola-sudan")), "ebola-sudan");
   // Alternating requests get the value of their own key, built only once
   for (int round = 0; round < 3; ++round) {
      EXPECT_EQ(*states.get(database, true, "cchf", make_for("wrong")), "cchf");
      EXPECT_EQ(*states.get(database, true, "ebola-sudan", make_for("wrong")), "ebola-sudan");
      EXPECT_EQ(*states.get(database, true, "data", make_for("wrong")), "data");
   }
   EXPECT_EQ(builds, 3);
}

TEST(PerDatabase, dropsTheValueWhenANewerDatabaseIsActive) {
   PerDatabase<int> states;
   int builds = 0;
   auto make = [&] { return std::make_shared<int>(++builds); };
   const auto old_database = std::make_shared<int>(0);
   const auto old_value = states.get(old_database, true, "data", make);
   const auto new_database = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(new_database, true, "data", make), 2);
   EXPECT_EQ(*old_value, 1);  // still usable by requests that hold it

   // A request still running on the old database gets a value that is not kept
   EXPECT_EQ(*states.get(old_database, false, "data", make), 3);
   EXPECT_EQ(*states.get(new_database, true, "data", make), 2);
   EXPECT_EQ(builds, 3);
}

TEST(PerDatabase, dropsTheValuesOfAllKeysWhenANewerDatabaseIsActive) {
   PerDatabase<int> states;
   int builds = 0;
   auto make = [&] { return std::make_shared<int>(++builds); };
   const auto old_database = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(old_database, true, "data", make), 1);
   EXPECT_EQ(*states.get(old_database, true, "cchf", make), 2);
   const auto new_database = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(new_database, true, "cchf", make), 3);
   EXPECT_EQ(*states.get(new_database, true, "data", make), 4);
   EXPECT_EQ(*states.get(new_database, true, "cchf", make), 3);
   EXPECT_EQ(builds, 4);
}
