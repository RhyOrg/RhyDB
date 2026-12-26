#pragma once

#include <cstdint>
#include <string>

#include <fmt/format.h>

namespace rhydb::query_engine::rhyql {

struct SourceLocation {
   uint32_t line = 1;
   uint32_t column = 1;

   [[nodiscard]] std::string toString() const { return fmt::format("{}:{}", line, column); }
};

struct SourceRange {
   SourceLocation start;
   SourceLocation end;
};

}  // namespace rhydb::query_engine::rhyql
