#include "lapis/lapis_cache.h"

#include <chrono>
#include <cstddef>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

using rhydb_app::lapis::CapturingStream;
using rhydb_app::lapis::ResultCache;

namespace {

/// Looks `key` up and, on a miss, stores `payload`.
bool lookupOrStore(ResultCache& cache, const std::string& key, const std::string& payload) {
   auto lookup = cache.lookup(key);
   if (lookup.entry != nullptr) {
      EXPECT_EQ(lookup.entry->payload, payload);
      return true;
   }
   EXPECT_NE(lookup.flight, nullptr);
   lookup.flight->complete(payload, 0.5);
   return false;
}

size_t cost(const std::string& key, const std::string& payload) {
   return key.size() + payload.size() + ResultCache::ENTRY_OVERHEAD_BYTES;
}

}  // namespace

TEST(ResultCache, missThenHit) {
   ResultCache cache{size_t{1024} * 1024};
   EXPECT_FALSE(lookupOrStore(cache, "a", "payload"));
   EXPECT_TRUE(lookupOrStore(cache, "a", "payload"));
   EXPECT_FALSE(lookupOrStore(cache, "b", "other"));
   const auto stats = cache.stats();
   EXPECT_EQ(stats.lookups, 3);
   EXPECT_EQ(stats.hits, 1);
   EXPECT_EQ(stats.misses, 2);
   EXPECT_EQ(stats.entries, 2);
   EXPECT_EQ(stats.bytes, cost("a", "payload") + cost("b", "other"));
   EXPECT_DOUBLE_EQ(stats.saved_cpu_seconds, 0.5);
}

TEST(ResultCache, evictsTheLeastRecentlyUsedEntryAtTheByteCap) {
   const std::string payload(100, 'x');
   ResultCache cache{3 * cost("k1", payload), ResultCache::DEFAULT_MAX_ENTRY_BYTES, 1};
   lookupOrStore(cache, "k1", payload);
   lookupOrStore(cache, "k2", payload);
   lookupOrStore(cache, "k3", payload);
   EXPECT_TRUE(lookupOrStore(cache, "k1", payload));  // k2 is now the least recently used
   lookupOrStore(cache, "k4", payload);
   EXPECT_EQ(cache.stats().evictions, 1);
   EXPECT_EQ(cache.stats().entries, 3);
   EXPECT_LE(cache.stats().bytes, 3 * cost("k1", payload));
   EXPECT_TRUE(lookupOrStore(cache, "k1", payload));
   EXPECT_FALSE(lookupOrStore(cache, "k2", payload));
}

TEST(ResultCache, rejectsOversizeEntries) {
   ResultCache cache{size_t{1024} * 1024, 10};
   EXPECT_FALSE(lookupOrStore(cache, "a", std::string(11, 'x')));
   EXPECT_FALSE(lookupOrStore(cache, "a", std::string(11, 'x')));
   auto lookup = cache.lookup("b");
   lookup.flight->complete(std::nullopt, 1);  // too large to capture
   EXPECT_EQ(cache.stats().rejected, 3);
   EXPECT_EQ(cache.stats().entries, 0);
   EXPECT_EQ(cache.stats().bytes, 0);
}

TEST(ResultCache, aZeroBudgetKeepsNothing) {
   ResultCache cache{0};
   EXPECT_FALSE(lookupOrStore(cache, "a", "x"));
   EXPECT_FALSE(lookupOrStore(cache, "a", "x"));
}

TEST(ResultCache, identicalConcurrentMissesAreComputedOnce) {
   ResultCache cache{size_t{1024} * 1024};
   auto leader = cache.lookup("k");
   ASSERT_NE(leader.flight, nullptr);
   std::vector<std::thread> waiters;
   std::atomic<int> hits{0};
   waiters.reserve(4);
   for (int i = 0; i < 4; ++i) {
      waiters.emplace_back([&] {
         auto lookup = cache.lookup("k");
         if (lookup.entry != nullptr && lookup.entry->payload == "result") {
            ++hits;
         }
      });
   }
   std::this_thread::sleep_for(std::chrono::milliseconds(50));
   EXPECT_EQ(hits, 0);
   leader.flight->complete("result", 1);
   for (auto& waiter : waiters) {
      waiter.join();
   }
   EXPECT_EQ(hits, 4);
   EXPECT_EQ(cache.stats().misses, 1);
}

TEST(ResultCache, waitersComputeThemselvesWhenTheLeaderFails) {
   ResultCache cache{size_t{1024} * 1024};
   auto leader = std::make_unique<ResultCache::Lookup>(cache.lookup("k"));
   std::thread waiter([&] {
      const auto lookup = cache.lookup("k");
      EXPECT_EQ(lookup.entry, nullptr);
      EXPECT_EQ(lookup.flight, nullptr);
   });
   std::this_thread::sleep_for(std::chrono::milliseconds(50));
   leader.reset();  // e.g. the query threw
   waiter.join();
   EXPECT_FALSE(lookupOrStore(cache, "k", "x"));  // no flight left behind
   EXPECT_TRUE(lookupOrStore(cache, "k", "x"));
}

TEST(ResultCache, aNewCacheForANewDatabaseStartsEmpty) {
   // One cache per loaded database (see PerDatabase): a swap starts over
   auto old_cache = std::make_shared<ResultCache>(1024 * 1024);
   lookupOrStore(*old_cache, "k", "old");
   const auto new_cache = std::make_shared<ResultCache>(1024 * 1024);
   EXPECT_FALSE(lookupOrStore(*new_cache, "k", "new"));
   EXPECT_TRUE(lookupOrStore(*old_cache, "k", "old"));
}

TEST(CapturingStream, copiesUpToTheLimit) {
   std::ostringstream sink;
   CapturingStream small{sink, 5};
   small << "abc" << 'd';
   EXPECT_EQ(small.captured(), "abcd");
   CapturingStream large{sink, 5};
   large << "abc" << "def";
   EXPECT_EQ(large.captured(), std::nullopt);
   EXPECT_EQ(sink.str(), "abcdabcdef");
}
