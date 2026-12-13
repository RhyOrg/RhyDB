#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <future>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <ostream>
#include <streambuf>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace rhydb_app::lapis {

/// LAPIS response payloads of one loaded database, keyed by everything that determines them.
/// The cache lives as long as its database, so an entry can never be stale.
///
/// LRU in shards, each with an equal part of the byte budget. Entries over `max_entry_bytes` are
/// not admitted. Identical concurrent misses are computed once: the first request gets a Flight,
/// the others wait for its result.
class ResultCache {
  public:
   static constexpr size_t DEFAULT_MAX_ENTRY_BYTES = size_t{1024} * 1024;
   static constexpr size_t ENTRY_OVERHEAD_BYTES = 100;
   static constexpr uint64_t LOG_EVERY_LOOKUPS = 1000;

   struct Entry {
      std::string payload;
      double compute_seconds = 0;
   };

   struct Stats {
      uint64_t lookups = 0;
      uint64_t hits = 0;
      uint64_t misses = 0;
      uint64_t rejected = 0;  // results too large to keep
      uint64_t evictions = 0;
      uint64_t bytes = 0;
      uint64_t entries = 0;
      double saved_cpu_seconds = 0;  // compute time of the entries that were hit

      [[nodiscard]] std::string toString() const;
   };

   /// The duty to compute a missing entry; requests for the same key wait for it. Destroyed
   /// without `complete()`, e.g. when the computation failed, it lets them compute it themselves.
   class Flight {
      friend class ResultCache;
      ResultCache& cache;
      std::string key;
      std::promise<std::shared_ptr<const Entry>> promise;
      bool done = false;

      void finish(std::shared_ptr<const Entry> entry);

     public:
      Flight(ResultCache& cache, std::string key);
      Flight(const Flight&) = delete;
      Flight& operator=(const Flight&) = delete;
      Flight(Flight&&) = delete;
      Flight& operator=(Flight&&) = delete;
      ~Flight();

      /// Keeps the payload if it fits; std::nullopt means it was too large to capture.
      void complete(std::optional<std::string> payload, double compute_seconds);
   };

   struct Lookup {
      std::shared_ptr<const Entry> entry;  // a hit
      std::unique_ptr<Flight> flight;      // a miss that this request computes and completes
      // Neither: a miss whose computation by another request failed or was too large
   };

   /// `name` identifies the cache in the stats it logs every LOG_EVERY_LOOKUPS lookups and when
   /// it is destroyed.
   explicit ResultCache(
      size_t max_bytes,
      size_t max_entry_bytes = DEFAULT_MAX_ENTRY_BYTES,
      size_t shard_count = 16,
      std::string name = ""
   );
   ResultCache(const ResultCache&) = delete;
   ResultCache& operator=(const ResultCache&) = delete;
   ResultCache(ResultCache&&) = delete;
   ResultCache& operator=(ResultCache&&) = delete;
   ~ResultCache();

   Lookup lookup(const std::string& key);

   [[nodiscard]] size_t maxEntryBytes() const { return max_entry_bytes; }

   [[nodiscard]] Stats stats() const;

  private:
   struct Shard {
      std::mutex mutex;
      std::list<std::pair<std::string, std::shared_ptr<const Entry>>> lru;  // most recent first
      std::unordered_map<std::string_view, decltype(lru)::iterator> index;  // views into `lru`
      size_t bytes = 0;
   };

   size_t max_entry_bytes;
   size_t shard_bytes;
   std::string name;
   std::vector<std::unique_ptr<Shard>> shards;

   std::mutex in_flight_mutex;
   std::unordered_map<std::string, std::shared_future<std::shared_ptr<const Entry>>> in_flight;

   std::atomic<uint64_t> lookups{0};
   std::atomic<uint64_t> hits{0};
   std::atomic<uint64_t> misses{0};
   std::atomic<uint64_t> rejected{0};
   std::atomic<uint64_t> evictions{0};
   std::atomic<uint64_t> bytes{0};
   std::atomic<uint64_t> entries{0};
   std::atomic<uint64_t> saved_microseconds{0};

   Shard& shardFor(std::string_view key);
   std::shared_ptr<const Entry> find(const std::string& key);
   std::shared_ptr<const Entry> insert(const std::string& key, Entry entry);
   Lookup hit(std::shared_ptr<const Entry> entry);
};

/// Writes through to `sink` and keeps a copy of the first `limit` bytes; `captured()` is empty
/// once more than that was written.
class CapturingStream : public std::ostream {
   class Buffer : public std::streambuf {
     public:
      std::ostream& sink;
      size_t limit;
      std::optional<std::string> copy = std::string{};

      Buffer(std::ostream& sink, size_t limit);

     protected:
      std::streamsize xsputn(const char* data, std::streamsize count) override;
      int_type overflow(int_type character) override;
   };

   Buffer buffer;

  public:
   CapturingStream(std::ostream& sink, size_t limit);

   std::optional<std::string> captured() { return std::move(buffer.copy); }
};

}  // namespace rhydb_app::lapis
