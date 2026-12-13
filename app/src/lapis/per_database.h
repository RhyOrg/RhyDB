#pragma once

#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>

namespace rhydb_app::lapis {

/// Values per loaded database and key (e.g. the LAPIS schema of each table), built on first use
/// and dropped once a newer database is active. Only the active database's values are kept: a
/// request still running on an older database during a swap gets a value of its own, which dies
/// with that request.
template <typename T>
class PerDatabase {
   std::mutex mutex;
   std::weak_ptr<const void> owner;
   std::map<std::string, std::shared_ptr<T>, std::less<>> values;

  public:
   /// The value of `key` for `database`. `make` returns a std::shared_ptr<T>. It runs under the
   /// lock, so that concurrent first requests build the value once.
   template <typename Make>
   std::shared_ptr<T> get(
      const std::shared_ptr<const void>& database,
      bool is_active,
      const std::string& key,
      Make make
   ) {
      const std::lock_guard lock(mutex);
      const bool same_owner = !owner.owner_before(database) && !database.owner_before(owner);
      if (same_owner) {
         if (const auto iter = values.find(key); iter != values.end()) {
            return iter->second;
         }
      }
      std::shared_ptr<T> fresh = make();
      if (is_active) {
         if (!same_owner) {
            values.clear();
            owner = database;
         }
         values[key] = fresh;
      }
      return fresh;
   }
};

}  // namespace rhydb_app::lapis
