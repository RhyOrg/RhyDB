#include "rhydb/query_engine/rhyql/standard_library.h"

#include <array>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/rhyql/ast_to_query.h"
#include "rhydb/query_engine/rhyql/function_definitions.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::rhyql::loadStandardLibrary;
using rhydb::query_engine::rhyql::parseAndConvertToQueryTree;
using rhydb::query_engine::rhyql::parseQuery;
using rhydb::query_engine::rhyql::QueryContext;
using rhydb::query_engine::rhyql::standardLibrary;
using rhydb::query_engine::rhyql::StandardLibraryFile;
using rhydb::query_engine::rhyql::standardLibraryFiles;
using ::testing::HasSubstr;
using ::testing::ThrowsMessage;

namespace {

std::string expanded(std::string_view query) {
   return parseQuery(query)->toString();
}

// The library shipped with RhyDB must load, so that it does not fail user queries.
TEST(StandardLibrary, loads) {
   EXPECT_FALSE(standardLibraryFiles().empty());
   EXPECT_NO_THROW((void)standardLibrary());
   EXPECT_TRUE(standardLibrary().find("reference").has_value());
}

TEST(StandardLibrary, filesAreInAlphabeticalOrder) {
   const auto files = standardLibraryFiles();
   for (size_t index = 1; index < files.size(); ++index) {
      EXPECT_LT(files[index - 1].name, files[index].name);
   }
}

TEST(StandardLibrary, filesMayContainComments) {
   const std::array files{
      StandardLibraryFile{
         .name = "a.rhyql",
         .source = "-- a comment\nlet f(x scalar) := x, -- another comment\n-- the end",
      },
   };
   const auto definitions = loadStandardLibrary(files);
   EXPECT_TRUE(definitions.find("f").has_value());
}

TEST(StandardLibrary, definitionsSeeEarlierFiles) {
   const std::array files{
      StandardLibraryFile{.name = "a.rhyql", .source = "let f(x scalar) := x,"},
      StandardLibraryFile{.name = "b.rhyql", .source = "let g(x scalar) := f(x),"},
   };
   const auto definitions = loadStandardLibrary(files);
   EXPECT_TRUE(definitions.find("g").has_value());
}

TEST(StandardLibrary, rejectsDefinitionsWithoutParameters) {
   const std::string_view source = "let f(x scalar) := x,\nlet v := data,";
   const std::array files{StandardLibraryFile{.name = "views.rhyql", .source = source}};
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(files); },
      ThrowsMessage<std::runtime_error>(HasSubstr(
         "invalid RhyQL standard library file 'views.rhyql': the definition 'v' at 2:1 has no "
         "parameters"
      ))
   );
}

TEST(StandardLibrary, rejectsInvalidFiles) {
   const std::array not_a_definition{StandardLibraryFile{.name = "a.rhyql", .source = "data"}};
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(not_a_definition); },
      ThrowsMessage<std::runtime_error>(
         HasSubstr("invalid RhyQL standard library file 'a.rhyql': Parse error at 1:1")
      )
   );
   const std::array duplicate{
      StandardLibraryFile{.name = "a.rhyql", .source = "let f(x scalar) := x,"},
      StandardLibraryFile{.name = "b.rhyql", .source = "let f(y scalar) := y,"},
   };
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(duplicate); },
      ThrowsMessage<std::runtime_error>(
         HasSubstr("invalid RhyQL standard library file 'b.rhyql': duplicate let 'f' at 1:1")
      )
   );
}

TEST(StandardLibrary, referenceLooksUpAReferenceSequence) {
   EXPECT_EQ(
      expanded("reference('main')"),
      "project(filter(reference_genomes, ((name = 'main') && (type = 'nucleotide'))), "
      "{sequence})"
   );
   EXPECT_EQ(
      expanded("reference('S', reference_type := 'amino_acid')"),
      "project(filter(reference_genomes, ((name = 'S') && (type = 'amino_acid'))), {sequence})"
   );
}

TEST(StandardLibrary, queryDefinitionsShadowTheLibrary) {
   EXPECT_EQ(expanded("let reference(x scalar) := data.limit(x), reference(1)"), "limit(data, 1)");
}

// The body of a library definition sees only the library, not the definitions of the query.
TEST(StandardLibrary, libraryDoesNotSeeQueryDefinitions) {
   EXPECT_EQ(
      expanded("let reference_genomes := data, reference('main')"),
      "project(filter(reference_genomes, ((name = 'main') && (type = 'nucleotide'))), "
      "{sequence})"
   );
}

TEST(StandardLibrary, errorsNameTheLibraryDefinition) {
   const std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>> no_tables;
   EXPECT_THAT(
      [&] {
         (void)parseAndConvertToQueryTree(
            "reference('main')", QueryContext{.catalog = Catalog::fromTables(no_tables)}
         );
      },
      ThrowsMessage<IllegalQueryException>(
         "in reference(...) at 1:1: table 'reference_genomes' not found in database"
      )
   );
}

// An error names the definitions that the failing node was expanded from, the outermost first:
// `reference(n)` is called in the body of firstReference, and only passed to first.
TEST(StandardLibrary, errorsNameTheEnclosingDefinitions) {
   const std::map<rhydb::schema::TableName, std::shared_ptr<rhydb::storage::Table>> no_tables;
   EXPECT_THAT(
      [&] {
         (void)parseAndConvertToQueryTree(
            "let first(t table) := t.limit(1),\n"
            "let firstReference(n scalar) := first(reference(n)),\n"
            "firstReference('main')",
            QueryContext{.catalog = Catalog::fromTables(no_tables)}
         );
      },
      ThrowsMessage<IllegalQueryException>(
         "in firstReference(...) at 3:1: in reference(...) at 3:1: table 'reference_genomes' not "
         "found in database"
      )
   );
}

}  // namespace
