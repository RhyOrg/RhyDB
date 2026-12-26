#include <string>
#include <vector>

#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include "rhydb/preprocessing/lineage_definition_file.h"
#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::common::LineageTreeAndIdMap;
using rhydb::preprocessing::LineageDefinitionFile;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

nlohmann::json createDataWithLineageValue(const std::string& primaryKey, nlohmann::json value) {
   return {
      {"primaryKey", primaryKey},
      {"pango_lineage", std::move(value)},
      {"segment1", nullptr},
      {"unaligned_segment1", nullptr},
      {"gene1", nullptr},
   };
}

// Rows carry canonical lineages as well as aliases. An alias matches exactly what its canonical
// lineage matches, whichever of the two is queried or stored.
const std::vector<nlohmann::json> DATA = {
   createDataWithLineageValue("id_0", "BASE.1"),
   createDataWithLineageValue("id_1", "B1"),
   createDataWithLineageValue("id_2", "CHILD"),
   createDataWithLineageValue("id_3", "C"),
   createDataWithLineageValue("id_4", "CHILD.2"),
   createDataWithLineageValue("id_5", "RECOMBINANT"),
   createDataWithLineageValue("id_6", "ISOLATED"),
   createDataWithLineageValue("id_7", "WITH'QUOTE"),
   createDataWithLineageValue("id_8", nullptr),
   createDataWithLineageValue("id_9", "ISOLATED_WITH_ALIAS"),
   createDataWithLineageValue("id_10", "IWA"),
   createDataWithLineageValue("id_11", "UNKNOWN"),
};

// The lineage hierarchy is available as the relation table `pango_lineage` and the alias table
// `pango_lineage_aliases`.
const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "pango_lineage"
      type: "string"
      generateIndex: true
      generateLineageIndex: test_lineage_index
  primaryKey: "primaryKey"
)";

const auto REFERENCE_GENOMES = ReferenceGenomes{
   {{"segment1", "A"}},
   {{"gene1", "*"}},
};

// ISOLATED has no parents and no children, so it is no endpoint of an edge of the hierarchy.
// ISOLATED_WITH_ALIAS has no parents and no children either, so its only edges are those to and
// from its alias.
const auto LINEAGE_TREE =
   LineageTreeAndIdMap::fromLineageDefinitionFile(LineageDefinitionFile::fromYAMLString(R"(
BASE.1:
  aliases:
  - B1
  parents: []
CHILD:
  aliases:
  - C
  - C_OTHER
  parents:
  - BASE.1
CHILD.2:
  parents:
  - BASE.1
RECOMBINANT:
  parents:
  - CHILD
  - CHILD.2
ISOLATED:
  parents: []
ISOLATED_WITH_ALIAS:
  aliases:
  - IWA
  parents: []
"WITH'QUOTE":
  parents: []
)"));

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = REFERENCE_GENOMES,
   .lineage_trees = {{"test_lineage_index", LINEAGE_TREE}},
};

const QueryTestScenario CANONICAL_LINEAGE_MATCHES_ITS_ALIASES = {
   .name = "CANONICAL_LINEAGE_MATCHES_ITS_ALIASES",
   .query =
      "data.filter(pango_lineage.lineageFromTables('BASE.1', pango_lineage, "
      "pango_lineage_aliases)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"B1","primaryKey":"id_1"}]
)"),
};

const QueryTestScenario ALIAS_MATCHES_ITS_CANONICAL_LINEAGE = {
   .name = "ALIAS_MATCHES_ITS_CANONICAL_LINEAGE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('C_OTHER', pango_lineage, "
      "pango_lineage_aliases)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"}]
)"),
};

const QueryTestScenario INCLUDING_SUBLINEAGES = {
   .name = "INCLUDING_SUBLINEAGES",
   .query =
      "data.filter(pango_lineage.lineageFromTables('BASE.1', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"B1","primaryKey":"id_1"},
{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"},
{"pango_lineage":"CHILD.2","primaryKey":"id_4"}]
)"),
};

const QueryTestScenario ALIAS_INCLUDING_SUBLINEAGES = {
   .name = "ALIAS_INCLUDING_SUBLINEAGES",
   .query =
      "data.filter(pango_lineage.lineageFromTables('B1', pango_lineage, pango_lineage_aliases, "
      "includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"B1","primaryKey":"id_1"},
{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"},
{"pango_lineage":"CHILD.2","primaryKey":"id_4"}]
)"),
};

const QueryTestScenario ALWAYS_FOLLOW = {
   .name = "ALWAYS_FOLLOW",
   .query =
      "data.filter(pango_lineage.lineageFromTables('CHILD', pango_lineage, pango_lineage_aliases, "
      "includeSublineages:=true, recombinantFollowingMode:='alwaysFollow'))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"},
{"pango_lineage":"RECOMBINANT","primaryKey":"id_5"}]
)"),
};

const QueryTestScenario FOLLOW_IF_FULLY_CONTAINED_IN_CLADE = {
   .name = "FOLLOW_IF_FULLY_CONTAINED_IN_CLADE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('BASE.1', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true, "
      "recombinantFollowingMode:='followIfFullyContainedInClade'))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"B1","primaryKey":"id_1"},
{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"},
{"pango_lineage":"CHILD.2","primaryKey":"id_4"},
{"pango_lineage":"RECOMBINANT","primaryKey":"id_5"}]
)"),
};

// RECOMBINANT's parents are not both below CHILD, so its clade ancestor is BASE.1.
const QueryTestScenario NOT_FULLY_CONTAINED_IN_CLADE = {
   .name = "NOT_FULLY_CONTAINED_IN_CLADE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('CHILD', pango_lineage, pango_lineage_aliases, "
      "includeSublineages:=true, recombinantFollowingMode:='followIfFullyContainedInClade'))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"}]
)"),
};

// Under the default 'doNotFollow', a recombinant lineage is reachable from none of its ancestors,
// so it only matches itself.
const QueryTestScenario RECOMBINANT_MATCHES_ITSELF = {
   .name = "RECOMBINANT_MATCHES_ITSELF",
   .query =
      "data.filter(pango_lineage.lineageFromTables('RECOMBINANT', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"RECOMBINANT","primaryKey":"id_5"}]
)"),
};

const QueryTestScenario ISOLATED_LINEAGE_MATCHES_ITSELF = {
   .name = "ISOLATED_LINEAGE_MATCHES_ITSELF",
   .query =
      "data.filter(pango_lineage.lineageFromTables('ISOLATED', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"ISOLATED","primaryKey":"id_6"}]
)"),
};

const QueryTestScenario ISOLATED_LINEAGE_MATCHES_ITS_ALIAS = {
   .name = "ISOLATED_LINEAGE_MATCHES_ITS_ALIAS",
   .query =
      "data.filter(pango_lineage.lineageFromTables('ISOLATED_WITH_ALIAS', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"ISOLATED_WITH_ALIAS","primaryKey":"id_9"},
{"pango_lineage":"IWA","primaryKey":"id_10"}]
)"),
};

const QueryTestScenario ALIAS_OF_ISOLATED_LINEAGE_MATCHES_ITS_CANONICAL_LINEAGE = {
   .name = "ALIAS_OF_ISOLATED_LINEAGE_MATCHES_ITS_CANONICAL_LINEAGE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('IWA', pango_lineage, pango_lineage_aliases, "
      "includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"ISOLATED_WITH_ALIAS","primaryKey":"id_9"},
{"pango_lineage":"IWA","primaryKey":"id_10"}]
)"),
};

const QueryTestScenario LINEAGE_CONTAINING_QUOTE = {
   .name = "LINEAGE_CONTAINING_QUOTE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('WITH''QUOTE', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"WITH'QUOTE","primaryKey":"id_7"}]
)"),
};

// The filter composes inside a boolean predicate.
const QueryTestScenario UNDER_AND = {
   .name = "UNDER_AND",
   .query =
      "data.filter(pango_lineage.lineageFromTables('BASE.1', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true) && "
      "(primaryKey = 'id_0' || primaryKey = 'id_4')).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"CHILD.2","primaryKey":"id_4"}]
)"),
};

// lineageFromTables is a rewrite of the query, so a lineage that is not in the tables just matches
// nothing, even when it is stored in the column.
const QueryTestScenario UNKNOWN_LINEAGE_MATCHES_NOTHING = {
   .name = "UNKNOWN_LINEAGE_MATCHES_NOTHING",
   .query =
      "data.filter(pango_lineage.lineageFromTables('UNKNOWN', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::array(),
};

const QueryTestScenario UNKNOWN_LINEAGE_WITHOUT_SUBLINEAGES_MATCHES_NOTHING = {
   .name = "UNKNOWN_LINEAGE_WITHOUT_SUBLINEAGES_MATCHES_NOTHING",
   .query =
      "data.filter(pango_lineage.lineageFromTables('UNKNOWN', pango_lineage, "
      "pango_lineage_aliases)).project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::array(),
};

const QueryTestScenario NULL_LINEAGE = {
   .name = "NULL_LINEAGE",
   .query =
      "data.filter(pango_lineage.lineageFromTables(null, pango_lineage, pango_lineage_aliases))"
      ".project({pango_lineage, primaryKey})",
   .expected_error_message =
      "lineageFromTables() does not accept null as the lineage; use isNull(\"pango_lineage\") "
      "instead",
};

const QueryTestScenario INVALID_RECOMBINANT_FOLLOWING_MODE = {
   .name = "INVALID_RECOMBINANT_FOLLOWING_MODE",
   .query =
      "data.filter(pango_lineage.lineageFromTables('BASE.1', pango_lineage, "
      "pango_lineage_aliases, includeSublineages:=true, recombinantFollowingMode:='sometimes'))"
      ".project({pango_lineage, primaryKey})",
   .expected_error_message =
      "invalid recombinantFollowingMode: 'sometimes'. Valid values are: alwaysFollow, "
      "followIfFullyContainedInClade, doNotFollow",
};

// `cladeOf(lineageEdges(...), <lineage>)` resolves aliases like lineageFromTables does. The
// recombinantFollowingModes of the edge helpers are tested in lineage_recombinant_graph.test.cpp.
struct CladeOfCase {
   std::string name;
   std::string lineage;
   std::vector<std::string> expected_primary_keys;
};

const std::vector<CladeOfCase> CLADE_OF_CASES = {
   {
      .name = "CANONICAL",
      .lineage = "'BASE.1'",
      .expected_primary_keys = {"id_0", "id_1", "id_2", "id_3", "id_4"},
   },
   {
      .name = "ALIAS",
      .lineage = "'B1'",
      .expected_primary_keys = {"id_0", "id_1", "id_2", "id_3", "id_4"},
   },
   {.name = "OTHER_ALIAS", .lineage = "'C_OTHER'", .expected_primary_keys = {"id_2", "id_3"}},
   {.name = "LEAF", .lineage = "'CHILD.2'", .expected_primary_keys = {"id_4"}},
   {.name = "RECOMBINANT", .lineage = "'RECOMBINANT'", .expected_primary_keys = {"id_5"}},
   {.name = "ISOLATED", .lineage = "'ISOLATED'", .expected_primary_keys = {"id_6"}},
   {
      .name = "ISOLATED_WITH_ALIAS",
      .lineage = "'ISOLATED_WITH_ALIAS'",
      .expected_primary_keys = {"id_9", "id_10"},
   },
   {.name = "ALIAS_OF_ISOLATED", .lineage = "'IWA'", .expected_primary_keys = {"id_9", "id_10"}},
   {.name = "QUOTE", .lineage = "'WITH''QUOTE'", .expected_primary_keys = {"id_7"}},
   {.name = "UNKNOWN", .lineage = "'UNKNOWN'", .expected_primary_keys = {}},
};

std::vector<QueryTestScenario> createCladeOfScenarios() {
   std::vector<QueryTestScenario> scenarios;
   for (const auto& clade_of_case : CLADE_OF_CASES) {
      nlohmann::json expected_result = nlohmann::json::array();
      for (const auto& primary_key : clade_of_case.expected_primary_keys) {
         expected_result.push_back({{"primaryKey", primary_key}});
      }
      scenarios.push_back({
         .name = fmt::format("CLADE_OF_{}", clade_of_case.name),
         .query = fmt::format(
            "data.filter(pango_lineage.in(cladeOf(lineageEdges(pango_lineage, "
            "pango_lineage_aliases), {})))"
            ".project({{primaryKey}})",
            clade_of_case.lineage
         ),
         .expected_query_result = expected_result,
      });
   }
   return scenarios;
}

const QueryTestScenario CLADE_OF_UNDER_AND = {
   .name = "CLADE_OF_UNDER_AND",
   .query =
      "data.filter(pango_lineage.in(cladeOf(lineageEdges(pango_lineage, pango_lineage_aliases), "
      "'BASE.1')) && (primaryKey = 'id_0' || primaryKey = 'id_5'))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"}]
)"),
};

// The helpers can be called as methods and with named arguments.
const QueryTestScenario CLADE_OF_AS_METHOD = {
   .name = "CLADE_OF_AS_METHOD",
   .query =
      "data.filter(pango_lineage.in(pango_lineage.lineageEdges(pango_lineage_aliases).cladeOf('B1')"
      "))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"BASE.1","primaryKey":"id_0"},
{"pango_lineage":"B1","primaryKey":"id_1"},
{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"},
{"pango_lineage":"CHILD.2","primaryKey":"id_4"}]
)"),
};

const QueryTestScenario CLADE_OF_WITH_NAMED_ARGUMENTS = {
   .name = "CLADE_OF_WITH_NAMED_ARGUMENTS",
   .query =
      "data.filter(pango_lineage.in(cladeOf(lineageName := 'CHILD', "
      "edges := lineageEdges(aliases := pango_lineage_aliases, lineages := pango_lineage))))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"}]
)"),
};

// An edge set defined once with `let` can be reused.
const QueryTestScenario CLADE_OF_EDGES_FROM_LET = {
   .name = "CLADE_OF_EDGES_FROM_LET",
   .query =
      "let pango := lineageEdges(pango_lineage, pango_lineage_aliases),"
      "data.filter(pango_lineage.in(pango.cladeOf('CHILD')))"
      ".project({pango_lineage, primaryKey})",
   .expected_query_result = nlohmann::json::parse(R"(
[{"pango_lineage":"CHILD","primaryKey":"id_2"},
{"pango_lineage":"C","primaryKey":"id_3"}]
)"),
};

// Like lineageFromTables, the helpers reject null: transitiveClosure() reports it at the argument
// of the call.
const QueryTestScenario CLADE_OF_NULL = {
   .name = "CLADE_OF_NULL",
   .query =
      "data.filter(pango_lineage.in(cladeOf(lineageEdges(pango_lineage, pango_lineage_aliases), "
      "null)))"
      ".project({pango_lineage, primaryKey})",
   .expected_error_message =
      "in cladeOf(...) at 1:30: a startingFrom vertex must be a literal value (int, float, "
      "string, bool, or date), a "
      "column reference, or a scalar function call at 1:90",
};

}  // namespace

QUERY_TEST(
   LineageFromTablesTest,
   TEST_DATA,
   ::testing::Values(
      CANONICAL_LINEAGE_MATCHES_ITS_ALIASES,
      ALIAS_MATCHES_ITS_CANONICAL_LINEAGE,
      INCLUDING_SUBLINEAGES,
      ALIAS_INCLUDING_SUBLINEAGES,
      ALWAYS_FOLLOW,
      FOLLOW_IF_FULLY_CONTAINED_IN_CLADE,
      NOT_FULLY_CONTAINED_IN_CLADE,
      RECOMBINANT_MATCHES_ITSELF,
      ISOLATED_LINEAGE_MATCHES_ITSELF,
      ISOLATED_LINEAGE_MATCHES_ITS_ALIAS,
      ALIAS_OF_ISOLATED_LINEAGE_MATCHES_ITS_CANONICAL_LINEAGE,
      LINEAGE_CONTAINING_QUOTE,
      UNDER_AND,
      UNKNOWN_LINEAGE_MATCHES_NOTHING,
      UNKNOWN_LINEAGE_WITHOUT_SUBLINEAGES_MATCHES_NOTHING,
      NULL_LINEAGE,
      INVALID_RECOMBINANT_FOLLOWING_MODE
   )
)

QUERY_TEST(
   LineageFromTablesCladeOfCasesTest,
   TEST_DATA,
   ::testing::ValuesIn(createCladeOfScenarios())
)

QUERY_TEST(
   LineageFromTablesCladeOfTest,
   TEST_DATA,
   ::testing::Values(
      CLADE_OF_UNDER_AND,
      CLADE_OF_AS_METHOD,
      CLADE_OF_WITH_NAMED_ARGUMENTS,
      CLADE_OF_EDGES_FROM_LET,
      CLADE_OF_NULL
   )
)
