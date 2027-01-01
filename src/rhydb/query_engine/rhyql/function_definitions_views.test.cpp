#include <algorithm>
#include <map>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include <fmt/format.h>
#include <fmt/ranges.h>
#include <gmock/gmock.h>
#include <gtest/gtest.h>
#include <nlohmann/json.hpp>

#include "rhydb/database.h"
#include "rhydb/query_engine/catalog.h"
#include "rhydb/query_engine/command/write_command.h"
#include "rhydb/query_engine/illegal_query_exception.h"
#include "rhydb/query_engine/planner.h"
#include "rhydb/query_engine/rhyql/ast_to_query.h"
#include "rhydb/query_engine/rhyql/function_definitions.h"
#include "rhydb/query_engine/rhyql/function_registry.h"
#include "rhydb/schema/builtin_tables.h"
#include "rhydb/test/query_fixture.test.h"

// The expansion of views by the definition expander (see parseQuery).

using rhydb::query_engine::Catalog;
using rhydb::query_engine::IllegalQueryException;
using rhydb::query_engine::command::WriteStatementRegistry;
using rhydb::query_engine::rhyql::findBuiltinSignature;
using rhydb::query_engine::rhyql::FunctionRegistry;
using rhydb::query_engine::rhyql::FunctionSignature;
using rhydb::query_engine::rhyql::parseQuery;
using rhydb::query_engine::rhyql::ScalarFunctionRegistry;
using rhydb::schema::TableName;
using ::testing::HasSubstr;
using ::testing::ThrowsMessage;

namespace {

nlohmann::json executeWrite(rhydb::Database& database, const std::string& statement) {
   return rhydb::test::writeResultToJson(
      database.executeWrite(statement, rhydb::config::QueryOptions{}, "test_request_id")
   );
}

nlohmann::json executeQuery(rhydb::Database& database, const std::string& query) {
   auto query_plan = rhydb::query_engine::Planner::planRhyQlQuery(
      query, database.tables, rhydb::config::QueryOptions{}, "test_request_id"
   );
   return rhydb::test::executeQueryToJsonArray(query_plan);
}

/// The view that most tests use, and its query
const std::string SWISS_QUERY = "data.filter(country = 'CH')";

/// The table `data` with the view `swiss` and the views `views`, appended directly to the view
/// definitions table (see rhydb::test::appendViewDefinitionRows), as createView would reject some
/// of them.
rhydb::Database makeDatabase(const std::vector<std::pair<std::string, std::string>>& views = {}) {
   rhydb::Database database;
   std::ignore = executeWrite(
      database,
      "createTable(data, {key := string, country := string, age := int}, primaryKey := key)"
   );
   std::stringstream data;
   data << R"({"key":"a","country":"CH","age":10})" << "\n"
        << R"({"key":"b","country":"DE","age":20})" << "\n"
        << R"({"key":"c","country":"CH","age":30})" << "\n";
   database.appendData(TableName{"data"}, data);
   std::stringstream rows;
   rows << nlohmann::json{{"name", "swiss"}, {"query", SWISS_QUERY}}.dump() << "\n";
   for (const auto& [name, query] : views) {
      rows << nlohmann::json{{"name", name}, {"query", query}}.dump() << "\n";
   }
   rhydb::test::appendViewDefinitionRows(database, rows.str());
   return database;
}

/// `query` with the views of `database` expanded, as a string
std::string expanded(const rhydb::Database& database, const std::string& query) {
   const auto catalog = Catalog::fromTables(database.tables);
   return parseQuery(query, catalog, findBuiltinSignature)->toString();
}

std::string expandedSwiss() {
   return parseQuery(SWISS_QUERY)->toString();
}

void expectQueryError(
   rhydb::Database& database,
   const std::string& query,
   const std::string& expected_message_part
) {
   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, query); },
      ThrowsMessage<IllegalQueryException>(HasSubstr(expected_message_part))
   );
}

}  // namespace

TEST(FunctionDefinitionsViews, expandsAViewAtTheRootOfAQuery) {
   const auto database = makeDatabase();
   EXPECT_EQ(expanded(database, "swiss"), expandedSwiss());
}

TEST(FunctionDefinitionsViews, expandsAViewAsTheInputOfAPipeline) {
   auto database = makeDatabase();
   EXPECT_EQ(
      expanded(database, "swiss.project({key})"),
      fmt::format("project({}, {{key}})", expandedSwiss())
   );
   EXPECT_EQ(
      executeQuery(database, "swiss.project({key}).order({key})"),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(FunctionDefinitionsViews, expandsAViewInASubquery) {
   auto database = makeDatabase();
   EXPECT_EQ(
      executeQuery(
         database, "data.filter(key.in(swiss.project({key}))).project({key}).order({key})"
      ),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(FunctionDefinitionsViews, expandsAViewOnTheRightOfAJoin) {
   auto database = makeDatabase();
   EXPECT_EQ(
      executeQuery(
         database,
         "data.join(swiss.map({k := key}).project({k}), on := key = k).project({key}).order({key})"
      ),
      nlohmann::json::parse(R"([{"key": "a"}, {"key": "c"}])")
   );
}

TEST(FunctionDefinitionsViews, expandsAViewBoundToAnyParameterWhereTheBodyUsesItAsARelation) {
   const auto database = makeDatabase();
   const auto limited = fmt::format("limit({}, 1)", expandedSwiss());
   EXPECT_EQ(expanded(database, "let f(t table) := t.limit(1), f(swiss)"), limited);
   EXPECT_EQ(expanded(database, "let f(t table := swiss) := t.limit(1), f()"), limited);
   EXPECT_EQ(expanded(database, "let f(t symbol) := t.limit(1), f(swiss)"), limited);
   EXPECT_EQ(expanded(database, "let f(t expression) := t.limit(1), f(swiss)"), limited);
   // A view in the argument of a standard library function
   EXPECT_EQ(
      expanded(database, "swiss.groupBy(by := {country}, aggs := {n := count()})"),
      fmt::format("group({}, {{country}}, {{n:=count()}})", expandedSwiss())
   );
}

TEST(FunctionDefinitionsViews, doesNotExpandAViewNameUsedAsAColumn) {
   const auto database = makeDatabase();
   EXPECT_EQ(expanded(database, "data.filter(swiss = 'x')"), "filter(data, (swiss = 'x'))");
   EXPECT_EQ(expanded(database, "data.project({swiss})"), "project(data, {swiss})");
   EXPECT_EQ(
      expanded(database, "let f(c expression) := data.filter(c = 'x'), f(swiss)"),
      "filter(data, (swiss = 'x'))"
   );
}

TEST(FunctionDefinitionsViews, doesNotExpandTheTargetOfAWriteStatement) {
   auto database = makeDatabase();
   EXPECT_THAT(
      [&]() { std::ignore = executeWrite(database, "data.insertInto(swiss)"); },
      ThrowsMessage<IllegalQueryException>(
         HasSubstr("insertInto(): 'swiss' is a view, not a table")
      )
   );
}

TEST(FunctionDefinitionsViews, rejectsAViewWhereOnlyATableNameIsAccepted) {
   auto database = makeDatabase();
   expectQueryError(
      database,
      "data.filter(country.lineageFromTables('CH', swiss, swiss))",
      "the view 'swiss' can only be used where a query is expected, e.g. as "
      "`swiss.project({...})`"
   );
   EXPECT_THAT(
      [&]() {
         std::ignore = executeWrite(
            database, "createTable(t, {a := zstdCompressedString(dictionary := swiss)})"
         );
      },
      ThrowsMessage<IllegalQueryException>(
         HasSubstr("the view 'swiss' can only be used where a query is expected")
      )
   );
}

TEST(FunctionDefinitionsViews, definitionsOfTheQueryShadowViews) {
   const auto database = makeDatabase();
   EXPECT_EQ(expanded(database, "let swiss := data.limit(1), swiss"), "limit(data, 1)");
}

TEST(FunctionDefinitionsViews, tablesShadowViews) {
   const auto database = makeDatabase({{"data", "swiss"}});
   EXPECT_EQ(expanded(database, "data"), "data");
}

TEST(FunctionDefinitionsViews, theQueryOfAViewDoesNotSeeTheDefinitionsOfTheQuery) {
   auto database = makeDatabase({{"usesX", "x.limit(1)"}});
   EXPECT_EQ(expanded(database, "let x := data, usesX"), "limit(x, 1)");
   expectQueryError(
      database, "let x := data, usesX", "in view 'usesX' at 1:16: table 'x' not found in database"
   );
}

TEST(FunctionDefinitionsViews, rejectsAViewThatRefersToItself) {
   auto database = makeDatabase({{"a", "b.limit(1)"}, {"b", "data.unionall(a)"}});
   expectQueryError(database, "a", "the view 'a' refers to itself: a -> b -> a");
   expectQueryError(database, "data.filter(key.in(b.project({key})))", "b -> a -> b");
}

TEST(FunctionDefinitionsViews, rejectsAViewThatDoesNotParse) {
   auto database = makeDatabase({{"broken", "data.filter("}});
   expectQueryError(database, "data.unionall(broken)", "in view 'broken' at 1:15: Parse error at ");
}

namespace {

/// Expects that `query` fails with exactly `expected_message`.
void expectExactQueryError(
   rhydb::Database& database,
   const std::string& query,
   const std::string& expected_message
) {
   EXPECT_THAT(
      [&]() { std::ignore = executeQuery(database, query); },
      ThrowsMessage<IllegalQueryException>(::testing::StrEq(expected_message))
   ) << query;
}

}  // namespace

// An error names the views and definitions that the failing node was expanded from, each once,
// the outermost first. An argument is attributed to where it was written, not to the definition
// it is passed to.
TEST(FunctionDefinitionsViews, attributesErrorsToTheViewsAndDefinitionsTheyOccurIn) {
   auto database = makeDatabase({
      {"inner", "data.project({key})"},
      {"o1", "inner.groupBy(by := {country}, aggs := {n := count()}).limit(5)"},
      {"o2", "inner.groupBy(by := {country}, aggs := {n := count()})"},
      {"o3", "o1.limit(1)"},
   });
   expectExactQueryError(
      database,
      "o1",
      "in view 'o1' at 1:1: group field 'country' references unknown column 'country' at 1:1"
   );
   expectExactQueryError(
      database,
      "o2",
      "in view 'o2' at 1:1: group field 'country' references unknown column 'country' at 1:1"
   );
   expectExactQueryError(
      database,
      "data.unionall(o3)",
      "in view 'o3' at 1:15: in view 'o1' at 1:15: group field 'country' references unknown "
      "column 'country' at 1:15"
   );
}

TEST(FunctionDefinitionsViews, attributesErrorsToTheDefinitionsTheyOccurIn) {
   auto database = makeDatabase();
   expectExactQueryError(
      database,
      "let g := data.groupBy(by := {missing}, aggs := {n := count()}), g",
      "in g(...) at 1:65: group field 'missing' references unknown column 'missing' at 1:65"
   );
   expectExactQueryError(
      database,
      "let g := data.groupBy(by := {missing}, aggs := {n := count()}),\nlet h := g.limit(1),\nh",
      "in h(...) at 3:1: in g(...) at 3:1: group field 'missing' references unknown column "
      "'missing' at 3:1"
   );
}

TEST(FunctionDefinitionsViews, limitsTheNodesThatViewsCreate) {
   // Each view doubles the size of the query
   std::vector<std::pair<std::string, std::string>> views{{"v0", "data"}};
   for (int i = 1; i <= 25; ++i) {
      views.emplace_back(fmt::format("v{}", i), fmt::format("v{}.unionall(v{})", i - 1, i - 1));
   }
   auto database = makeDatabase(views);
   expectQueryError(database, "v25", "creates more than 1000000 nodes");
}

TEST(FunctionDefinitionsViews, limitsTheDepthOfTheExpansionBeforeRecursingPastIt) {
   // As deep as the parser allows, nested in each other
   std::vector<std::pair<std::string, std::string>> views{{"v0", "data"}};
   for (int i = 1; i <= 100; ++i) {
      std::string query = fmt::format("v{}", i - 1);
      for (int filter = 0; filter < 90; ++filter) {
         query += ".filter(age > 0)";
      }
      views.emplace_back(fmt::format("v{}", i), query);
   }
   auto database = makeDatabase(views);
   expectQueryError(database, "v100", "is nested too deeply, the maximum nesting depth is 200");
}

TEST(FunctionDefinitionsViews, theFilterOfGetFilteredBitmapIsNoRelation) {
   auto database = makeDatabase();
   EXPECT_EQ(database.getFilteredBitmap("data", "key.in(swiss.project({key}))").cardinality(), 2);
}

namespace {

/// The relation parameters of the builtin functions and write statements, as `function.parameter`
std::set<std::string> relationParameters() {
   std::set<std::string> result;
   const auto add = [&](const std::string& name, const FunctionSignature& signature) {
      for (const auto& parameter : signature.parameters) {
         if (parameter.relation) {
            result.insert(fmt::format("{}.{}", name, parameter.name));
         }
      }
   };
   for (const auto& [name, entry] : FunctionRegistry::instance().entries()) {
      add(name, entry.signature);
   }
   for (const auto& [name, entry] : ScalarFunctionRegistry::instance().entries()) {
      add(name, entry.signature);
   }
   for (const auto& [name, entry] : WriteStatementRegistry::instance().entries()) {
      add(name, entry.signature);
   }
   return result;
}

/// The table `data` with sequences and parent keys, the table `other` and the view `swiss`
rhydb::Database makeRichDatabase() {
   rhydb::Database database;
   std::stringstream reference_genomes;
   reference_genomes << R"({"name":"main","type":"nucleotide","sequence":"ACGT"})" << "\n"
                     << R"({"name":"S","type":"amino_acid","sequence":"MYK*"})" << "\n";
   database.appendData(
      TableName{std::string{rhydb::schema::REFERENCE_GENOMES_TABLE_NAME}}, reference_genomes
   );
   std::ignore = executeWrite(
      database,
      "createTable(data, {key := string, country := string, age := int, parent := string, "
      "main := nucleotideSequence(reference := main), \"S\" := aminoAcidSequence(reference := "
      "\"S\")}, primaryKey := key)"
   );
   std::ignore = executeWrite(
      database, "createTable(other, {key := string, country := string}, primaryKey := key)"
   );
   std::stringstream data;
   data << R"({"key":"a","country":"CH","age":10,"parent":null,)"
        << R"("main":{"sequence":"ACGA","insertions":["2:TT"]},)"
        << R"("S":{"sequence":"MYR*","insertions":["1:EE"]}})" << "\n"
        << R"({"key":"b","country":"DE","age":20,"parent":"a",)"
        << R"("main":{"sequence":"ACGT","insertions":[]},"S":{"sequence":"MYK*","insertions":[]}})"
        << "\n"
        << R"({"key":"c","country":"CH","age":30,"parent":"a",)"
        << R"("main":{"sequence":"TCGT","insertions":[]},"S":{"sequence":"MYK*","insertions":[]}})"
        << "\n";
   database.appendData(TableName{"data"}, data);
   std::stringstream rows;
   rows << nlohmann::json{{"name", "swiss"}, {"query", SWISS_QUERY}}.dump() << "\n";
   rhydb::test::appendViewDefinitionRows(database, rows.str());
   return database;
}

/// The rows of the result of `statement` (a query, or a write statement if `write`) on a new rich
/// database in a canonical order, or its error without source locations
std::string outcome(const std::string& statement, bool write) {
   auto database = makeRichDatabase();
   try {
      auto result = write ? executeWrite(database, statement) : executeQuery(database, statement);
      std::vector<std::string> rows;
      for (const auto& row : result) {
         rows.push_back(row.dump());
      }
      std::ranges::sort(rows);
      return fmt::format("{}", fmt::join(rows, "\n"));
   } catch (const IllegalQueryException& exception) {
      static const std::regex location{R"(\d+:\d+)"};
      return fmt::format("error: {}", std::regex_replace(exception.what(), location, "L:C"));
   }
}

}  // namespace

// The relation flag of every builtin parameter agrees with its handler: a view as the argument
// gives the same result as its query written out.
TEST(FunctionDefinitionsViews, everyRelationParameterAcceptsAView) {
   // The statements, with `$` in place of the relation
   const std::map<std::string, std::string> statements{
      {"filter.input", "$.filter(age > 15)"},
      {"schema.input", "$.schema()"},
      {"group.input", "$.group({country}, {n := count()})"},
      {"project.input", "$.project({key})"},
      {"projectout.input", "$.projectout({main, S})"},
      {"map.input", "$.map({a := age}).project({a})"},
      {"mutations.input", "$.mutations(minProportion := 0.1)"},
      {"aminoAcidMutations.input", "$.aminoAcidMutations(minProportion := 0.1)"},
      {"insertions.input", "$.insertions()"},
      {"aminoAcidInsertions.input", "$.aminoAcidInsertions()"},
      {"limit.input", "$.limit(1).project({key})"},
      {"offset.input", "$.offset(1).project({key})"},
      {"order.input", "$.order({key}).project({key})"},
      {"withOrdinality.input", "$.withOrdinality().project({key, ordinality})"},
      {"mostRecentCommonAncestor.input", "$.mostRecentCommonAncestor(key)"},
      {"phyloSubtree.input", "$.phyloSubtree(key)"},
      {"unionall.left", "$.project({key}).unionall(data.project({key}))"},
      {"unionall.right", "data.project({key}).unionall($.project({key}))"},
      {"join.left", "$.project({key}).join(data.map({k := key}).project({k}), on := key = k)"},
      {"join.right", "data.project({key}).join($.map({k := key}).project({k}), on := key = k)"},
      {"transitiveClosure.input", "$.transitiveClosure(parent, key)"},
      {"in.values", "data.filter(key.in($.project({key}))).project({key})"},
      {"insertInto.input", "$.project({key, country}).insertInto(other)"},
   };
   // The statements that are write statements, and those that fail as the database cannot satisfy
   // them
   const std::set<std::string> writes{"insertInto.input"};
   const std::set<std::string> failing{"mostRecentCommonAncestor.input", "phyloSubtree.input"};

   std::set<std::string> covered;
   for (const auto& [parameter, statement] : statements) {
      covered.insert(parameter);
      const bool write = writes.contains(parameter);
      const auto with = [&](const std::string& relation) {
         std::string result = statement;
         result.replace(result.find('$'), 1, relation);
         return result;
      };
      const auto with_view = outcome(with("swiss"), write);
      EXPECT_EQ(with_view, outcome(with(SWISS_QUERY), write)) << parameter;
      EXPECT_EQ(with_view.starts_with("error: "), failing.contains(parameter))
         << parameter << ": " << with_view;
   }
   EXPECT_EQ(covered, relationParameters());
}

TEST(FunctionDefinitionsViews, theRegistriesShareNoNames) {
   // The definition expander looks up the relation parameters of a call by its name alone
   std::set<std::string> names;
   size_t count = 0;
   for (const auto& [name, entry] : FunctionRegistry::instance().entries()) {
      names.insert(name);
      ++count;
   }
   for (const auto& [name, entry] : ScalarFunctionRegistry::instance().entries()) {
      names.insert(name);
      ++count;
   }
   for (const auto& [name, entry] : WriteStatementRegistry::instance().entries()) {
      names.insert(name);
      ++count;
   }
   EXPECT_EQ(names.size(), count);
}
