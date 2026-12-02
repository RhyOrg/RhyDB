#include "rhydb/query_engine/saneql/standard_library.h"

#include <exception>
#include <stdexcept>
#include <utility>

#include <fmt/format.h>

#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/saneql/parser.h"

namespace rhydb::query_engine::saneql {

FunctionDefinitions loadStandardLibrary(std::span<const StandardLibraryFile> files) {
   FunctionDefinitions definitions;
   for (const auto& file : files) {
      try {
         for (auto& definition : Parser(file.source).parseDefinitions()) {
            // A definition without parameters would make a bare name refer to a hidden table or
            // value in every query.
            CHECK_RHYDB_QUERY(
               !definition.parameters.empty(),
               "the definition '{}' at {} has no parameters, but the standard library may only "
               "define functions with parameters",
               definition.name,
               definition.location.toString()
            );
            definitions.add(std::move(definition));
         }
      } catch (const std::exception& exception) {
         throw std::runtime_error(
            fmt::format(
               "invalid SaneQL standard library file '{}': {}", file.name, exception.what()
            )
         );
      }
   }
   return definitions;
}

const FunctionDefinitions& standardLibrary() {
   static const FunctionDefinitions library = loadStandardLibrary(standardLibraryFiles());
   return library;
}

}  // namespace rhydb::query_engine::saneql
