#include "lapis/per_database.h"

#include <memory>

#include <gtest/gtest.h>

using rhydb_app::lapis::PerDatabase;

TEST(PerDatabase, buildsTheValueOncePerDatabase) {
   PerDatabase<int> states;
   int builds = 0;
   auto make = [&] { return std::make_shared<int>(++builds); };
   const auto first = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(first, true, make), 1);
   EXPECT_EQ(*states.get(first, true, make), 1);
   EXPECT_EQ(builds, 1);
}

TEST(PerDatabase, dropsTheValueWhenANewerDatabaseIsActive) {
   PerDatabase<int> states;
   int builds = 0;
   auto make = [&] { return std::make_shared<int>(++builds); };
   const auto old_database = std::make_shared<int>(0);
   const auto old_value = states.get(old_database, true, make);
   const auto new_database = std::make_shared<int>(0);
   EXPECT_EQ(*states.get(new_database, true, make), 2);
   EXPECT_EQ(*old_value, 1);  // still usable by requests that hold it

   // A request still running on the old database gets a value that is not kept
   EXPECT_EQ(*states.get(old_database, false, make), 3);
   EXPECT_EQ(*states.get(new_database, true, make), 2);
   EXPECT_EQ(builds, 3);
}
