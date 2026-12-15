#include "lapis/lapis_cache.h"

#include <algorithm>
#include <functional>
#include <utility>

#include <fmt/format.h>
#include <spdlog/spdlog.h>

namespace rhydb_app::lapis {

std::string ResultCache::Stats::toString() const {
   return fmt::format(
      "lookups={} hits={} misses={} rejected={} evictions={} entries={} bytes={} "
      "saved_cpu_seconds={:.3f}",
      lookups,
      hits,
      misses,
      rejected,
      evictions,
      entries,
      bytes,
      saved_cpu_seconds
   );
}

ResultCache::Flight::Flight(ResultCache& cache, std::string key)
    : cache(cache),
      key(std::move(key)) {}

ResultCache::Flight::~Flight() {
   if (!done) {
      finish(nullptr);
   }
}

void ResultCache::Flight::finish(std::shared_ptr<const Entry> entry) {
   done = true;
   {
      const std::scoped_lock lock(cache.in_flight_mutex);
      cache.in_flight.erase(key);
   }
   promise.set_value(std::move(entry));
}

void ResultCache::Flight::complete(std::optional<std::string> payload, double compute_seconds) {
   std::shared_ptr<const Entry> entry;
   if (payload && payload->size() <= cache.max_entry_bytes) {
      entry = cache.insert(
         key, Entry{.payload = std::move(*payload), .compute_seconds = compute_seconds}
      );
   }
   if (entry == nullptr) {
      ++cache.rejected;
   }
   finish(std::move(entry));
}

ResultCache::ResultCache(
   size_t max_bytes,
   size_t max_entry_bytes,
   size_t shard_count,
   std::string name
)
    : max_entry_bytes(max_entry_bytes),
      shard_bytes(max_bytes / std::max<size_t>(shard_count, 1)),
      name(std::move(name)) {
   for (size_t i = 0; i < std::max<size_t>(shard_count, 1); ++i) {
      shards.push_back(std::make_unique<Shard>());
   }
}

ResultCache::~ResultCache() {
   if (lookups > 0) {
      SPDLOG_INFO("LAPIS result cache {} dropped: {}", name, stats().toString());
   }
}

ResultCache::Shard& ResultCache::shardFor(std::string_view key) {
   return *shards[std::hash<std::string_view>{}(key) % shards.size()];
}

std::shared_ptr<const ResultCache::Entry> ResultCache::find(const std::string& key) {
   auto& shard = shardFor(key);
   const std::scoped_lock lock(shard.mutex);
   const auto iter = shard.index.find(key);
   if (iter == shard.index.end()) {
      return nullptr;
   }
   shard.lru.splice(shard.lru.begin(), shard.lru, iter->second);
   return iter->second->second;
}

std::shared_ptr<const ResultCache::Entry> ResultCache::insert(const std::string& key, Entry entry) {
   const size_t cost = entry.payload.size() + key.size() + ENTRY_OVERHEAD_BYTES;
   if (cost > shard_bytes) {
      return nullptr;
   }
   auto shared = std::make_shared<const Entry>(std::move(entry));
   auto& shard = shardFor(key);
   const std::scoped_lock lock(shard.mutex);
   auto remove = [&](decltype(Shard::lru)::iterator iter) {
      const size_t removed =
         iter->second->payload.size() + iter->first.size() + ENTRY_OVERHEAD_BYTES;
      shard.bytes -= removed;
      bytes -= removed;
      --entries;
      shard.index.erase(iter->first);
      shard.lru.erase(iter);
   };
   if (const auto existing = shard.index.find(key); existing != shard.index.end()) {
      remove(existing->second);
   }
   while (shard.bytes + cost > shard_bytes) {
      remove(std::prev(shard.lru.end()));
      ++evictions;
   }
   shard.lru.emplace_front(key, shared);
   shard.index.emplace(shard.lru.front().first, shard.lru.begin());
   shard.bytes += cost;
   bytes += cost;
   ++entries;
   return shared;
}

ResultCache::Lookup ResultCache::hit(std::shared_ptr<const Entry> entry) {
   ++hits;
   saved_microseconds += static_cast<uint64_t>(entry->compute_seconds * 1e6);
   return Lookup{.entry = std::move(entry)};
}

ResultCache::Lookup ResultCache::lookup(const std::string& key) {
   if (++lookups % LOG_EVERY_LOOKUPS == 0) {
      SPDLOG_INFO("LAPIS result cache {}: {}", name, stats().toString());
   }
   if (auto entry = find(key)) {
      return hit(std::move(entry));
   }
   std::shared_future<std::shared_ptr<const Entry>> pending;
   {
      const std::scoped_lock lock(in_flight_mutex);
      if (auto entry = find(key)) {  // completed meanwhile
         return hit(std::move(entry));
      }
      const auto iter = in_flight.find(key);
      if (iter == in_flight.end()) {
         auto flight = std::make_unique<Flight>(*this, key);
         in_flight.emplace(key, flight->promise.get_future().share());
         ++misses;
         return Lookup{.flight = std::move(flight)};
      }
      pending = iter->second;
   }
   if (auto entry = pending.get()) {
      return hit(std::move(entry));
   }
   ++misses;
   return {};
}

ResultCache::Stats ResultCache::stats() const {
   return Stats{
      .lookups = lookups,
      .hits = hits,
      .misses = misses,
      .rejected = rejected,
      .evictions = evictions,
      .bytes = bytes,
      .entries = entries,
      .saved_cpu_seconds = static_cast<double>(saved_microseconds) / 1e6,
   };
}

CapturingStream::Buffer::Buffer(std::ostream& sink, size_t limit)
    : sink(sink),
      limit(limit) {}

std::streamsize CapturingStream::Buffer::xsputn(const char* data, std::streamsize count) {
   if (copy) {
      if (copy->size() + static_cast<size_t>(count) > limit) {
         copy.reset();
      } else {
         copy->append(data, static_cast<size_t>(count));
      }
   }
   sink.write(data, count);
   if (!sink) {
      // What was copied is not the whole result
      copy.reset();
      return 0;
   }
   return count;
}

CapturingStream::Buffer::int_type CapturingStream::Buffer::overflow(int_type character) {
   if (traits_type::eq_int_type(character, traits_type::eof())) {
      return traits_type::not_eof(character);
   }
   const char as_char = traits_type::to_char_type(character);
   return xsputn(&as_char, 1) == 1 ? character : traits_type::eof();
}

CapturingStream::CapturingStream(std::ostream& sink, size_t limit)
    : std::ostream(nullptr),
      buffer(sink, limit) {
   rdbuf(&buffer);
}

}  // namespace rhydb_app::lapis
