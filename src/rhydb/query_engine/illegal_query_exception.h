#pragma once

#include <stdexcept>
#include <string>
#include <utility>

#include <fmt/format.h>

#define CHECK_RHYDB_QUERY(condition, ...)                               \
   do {                                                                 \
      const bool condition_bool = condition;                            \
      if (!(condition_bool)) {                                          \
         throw rhydb::query_engine::IllegalQueryException(__VA_ARGS__); \
      }                                                                 \
   } while (0);

namespace rhydb::query_engine {

class [[maybe_unused]] IllegalQueryException : public std::runtime_error {
  public:
   explicit IllegalQueryException(const std::string& error_message)
       : std::runtime_error(error_message) {}

   template <typename... Args>
   explicit IllegalQueryException(fmt::format_string<Args...> fmt_str, Args&&... args)
       : std::runtime_error(fmt::format(fmt_str, std::forward<Args>(args)...)) {}
};

/// A query refers to a column that the input does not have. Callers that care which column (e.g.
/// to tell a reference to an outer table's column) read it instead of parsing the message.
class [[maybe_unused]] UnknownColumnException : public IllegalQueryException {
   std::string column_name;

  public:
   template <typename... Args>
   explicit UnknownColumnException(
      std::string column_name,
      fmt::format_string<Args...> fmt_str,
      Args&&... args
   )
       : IllegalQueryException(fmt_str, std::forward<Args>(args)...),
         column_name(std::move(column_name)) {}

   [[nodiscard]] const std::string& columnName() const { return column_name; }
};

}  // namespace rhydb::query_engine
