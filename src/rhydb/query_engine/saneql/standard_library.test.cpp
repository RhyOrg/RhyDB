#include "rhydb/query_engine/saneql/standard_library.h"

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
#include "rhydb/query_engine/saneql/ast_to_query.h"
#include "rhydb/query_engine/saneql/function_definitions.h"

using rhydb::query_engine::Catalog;
using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::saneql::loadStandardLibrary;
using rhydb::query_engine::saneql::parseAndConvertToQueryTree;
using rhydb::query_engine::saneql::parseQuery;
using rhydb::query_engine::saneql::QueryContext;
using rhydb::query_engine::saneql::standardLibrary;
using rhydb::query_engine::saneql::StandardLibraryFile;
using rhydb::query_engine::saneql::standardLibraryFiles;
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
         .name = "a.saneql",
         .source = "-- a comment\nlet f(x scalar) := x, -- another comment\n-- the end",
      },
   };
   const auto definitions = loadStandardLibrary(files);
   EXPECT_TRUE(definitions.find("f").has_value());
}

TEST(StandardLibrary, definitionsSeeEarlierFiles) {
   const std::array files{
      StandardLibraryFile{.name = "a.saneql", .source = "let f(x scalar) := x,"},
      StandardLibraryFile{.name = "b.saneql", .source = "let g(x scalar) := f(x),"},
   };
   const auto definitions = loadStandardLibrary(files);
   EXPECT_TRUE(definitions.find("g").has_value());
}

TEST(StandardLibrary, rejectsDefinitionsWithoutParameters) {
   const std::string_view source = "let f(x scalar) := x,\nlet v := data,";
   const std::array files{StandardLibraryFile{.name = "views.saneql", .source = source}};
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(files); },
      ThrowsMessage<std::runtime_error>(HasSubstr(
         "invalid SaneQL standard library file 'views.saneql': the definition 'v' at 2:1 has no "
         "parameters"
      ))
   );
}

TEST(StandardLibrary, rejectsInvalidFiles) {
   const std::array not_a_definition{StandardLibraryFile{.name = "a.saneql", .source = "data"}};
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(not_a_definition); },
      ThrowsMessage<std::runtime_error>(
         HasSubstr("invalid SaneQL standard library file 'a.saneql': Parse error at 1:1")
      )
   );
   const std::array duplicate{
      StandardLibraryFile{.name = "a.saneql", .source = "let f(x scalar) := x,"},
      StandardLibraryFile{.name = "b.saneql", .source = "let f(y scalar) := y,"},
   };
   EXPECT_THAT(
      [&] { (void)loadStandardLibrary(duplicate); },
      ThrowsMessage<std::runtime_error>(
         HasSubstr("invalid SaneQL standard library file 'b.saneql': duplicate let 'f' at 1:1")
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

// An error names each definition from whose body an enclosing node was expanded, innermost last.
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
         "in first(...) at 3:1: in reference(...) at 3:1: table 'reference_genomes' not found in "
         "database"
      )
   );
}

}  // namespace
