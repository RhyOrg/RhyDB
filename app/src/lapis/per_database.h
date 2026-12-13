#pragma once

#include <memory>
#include <mutex>

namespace rhydb_app::lapis {

/// One value per loaded database (e.g. its LAPIS schema), built on first use and dropped once a
/// newer database is active. Only the active database's value is kept: a request still running
/// on an older database during a swap gets a value of its own, which dies with that request.
template <typename T>
class PerDatabase {
   std::mutex mutex;
   std::weak_ptr<const void> owner;
   std::shared_ptr<T> value;

  public:
   /// `make` returns a std::shared_ptr<T>. It runs under the lock, so that concurrent first
   /// requests build the value once.
   template <typename Make>
   std::shared_ptr<T> get(const std::shared_ptr<const void>& database, bool is_active, Make make) {
      const std::lock_guard lock(mutex);
      const bool same_owner = !owner.owner_before(database) && !database.owner_before(owner);
      if (value != nullptr && same_owner) {
         return value;
      }
      std::shared_ptr<T> fresh = make();
      if (is_active) {
         owner = database;
         value = fresh;
      }
      return fresh;
   }
};

}  // namespace rhydb_app::lapis
