#include "lapis_query.h"

#include <gtest/gtest.h>

using rhydb_app::lapis::Endpoint;
using rhydb_app::lapis::FieldType;
using rhydb_app::lapis::LapisBadRequest;
using rhydb_app::lapis::LapisSchema;
using rhydb_app::lapis::Params;

namespace {

LapisSchema testSchema() {
   return LapisSchema{
      .table = "data",
      .primary_key = "primaryKey",
      .metadata =
         {
            {.name = "primaryKey", .type = FieldType::STRING},
            {.name = "date", .type = FieldType::DATE},
            {.name = "country", .type = FieldType::STRING},
            {.name = "pangoLineage", .type = FieldType::STRING, .is_lineage = true},
            {.name = "age", .type = FieldType::INT},
            {.name = "qc_value", .type = FieldType::FLOAT},
            {.name = "test_boolean_column", .type = FieldType::BOOLEAN},
         },
      .nucleotide_sequences = {"main"},
      .genes = {"S", "ORF1a"},
   };
}

std::string translate(Endpoint endpoint, const Params& params) {
   const auto schema = testSchema();
   return toSaneQl(parseRequest(endpoint, params, schema), schema);
}

}  // namespace

// Expected strings follow LAPIS' RhyDbQueryToSaneQlTest.kt
TEST(LapisQuery, aggregatedWithoutFilters) {
   EXPECT_EQ(
      translate(Endpoint::AGGREGATED, {}),
      R"("data".filter(true).group(by:={}, aggs:={"count":=count()}))"
   );
}

TEST(LapisQuery, aggregatedWithFieldsOrderLimitOffset) {
   EXPECT_EQ(
      translate(
         Endpoint::AGGREGATED,
         {{"fields", {"COUNTRY,date"}},
          {"orderBy", {"date:descending", "country"}},
          {"limit", {"100"}},
          {"offset", {"50"}}}
      ),
      R"("data".filter(true).group(by:={"country", "date"}, aggs:={"count":=count()}).order(by:={"date".desc(), "country"}).offset(50).limit(100))"
   );
}

TEST(LapisQuery, filtersOfEveryType) {
   EXPECT_EQ(
      translate(
         Endpoint::AGGREGATED,
         {{"country", {"Côte d'Ivoire"}},
          {"dateFrom", {"2021-03-31"}},
          {"dateTo", {"2022-06-03"}},
          {"age", {"42"}},
          {"qc_valueFrom", {"0.5"}},
          {"test_boolean_column", {"TRUE"}},
          {"pangoLineage", {"B.1.1.7*", "A"}},
          {"country.regex", {"^S"}},
          {"age.isNull", {"false"}}}
      ),
      R"("data".filter(("country" = 'Côte d''Ivoire') && "date".between('2021-03-31'::date, '2022-06-03'::date) && ("age" = 42) && "qc_value" >= 0.5 && ("test_boolean_column" = true) && ("pangoLineage".in(cladeOf(lineageEdges("pangoLineage", "pangoLineage_aliases"), 'B.1.1.7')) || "pangoLineage".lineageFromTables('A', "pangoLineage", "pangoLineage_aliases", includeSublineages:=false)) && ("country".like('^S')) && isNotNull("age")).group(by:={}, aggs:={"count":=count()}))"
   );
}

TEST(LapisQuery, nullAndExactDate) {
   EXPECT_EQ(
      translate(
         Endpoint::DETAILS, {{"date", {"2021-01-01", std::nullopt}}, {"fields", {"primaryKey"}}}
      ),
      R"("data".filter(("date".between('2021-01-01'::date, '2021-01-01'::date) || isNull("date"))).project({"primaryKey"}))"
   );
}

TEST(LapisQuery, mutationAndInsertionFilters) {
   EXPECT_EQ(
      translate(
         Endpoint::AGGREGATED,
         {{"nucleotideMutations", {"A123T,main:456,MAYBE(789-)"}},
          {"aminoAcidMutations", {"s:484K", "ORF1a:100"}},
          {"nucleotideInsertions", {"ins_123:AC?G"}},
          {"aminoAcidInsertions", {"ins_S:214:EP*E"}}}
      ),
      R"("data".filter(nucleotideEquals(position:=123, symbol:='T', sequenceName:='main') && hasMutation(position:=456, sequenceName:='main') && maybe(nucleotideEquals(position:=789, symbol:='-', sequenceName:='main')) && aminoAcidEquals(position:=484, symbol:='K', sequenceName:='S') && hasAAMutation(position:=100, sequenceName:='ORF1a') && insertionContains(position:=123, value:='AC.*G', sequenceName:='main') && aminoAcidInsertionContains(position:=214, value:='EP\*E', sequenceName:='S')).group(by:={}, aggs:={"count":=count()}))"
   );
}

TEST(LapisQuery, mutationsEndpoint) {
   EXPECT_EQ(
      translate(Endpoint::NUCLEOTIDE_MUTATIONS, {{"minProportion", {"0.0001"}}}),
      R"("data".filter(true).mutations(minProportion:=1e-04))"
   );
   EXPECT_EQ(
      translate(
         Endpoint::AMINO_ACID_MUTATIONS,
         {{"fields", {"mutation,count"}}, {"orderBy", {"mutation:descending"}}}
      ),
      R"("data".filter(true).aminoAcidMutations(minProportion:=0.05, fields:={"count", "mutationFrom", "mutationTo", "position", "sequenceName"}).order(by:={"sequenceName".desc(), "mutationFrom".desc(), "position".desc(), "mutationTo".desc()}))"
   );
}

TEST(LapisQuery, insertionsEndpoint) {
   EXPECT_EQ(
      translate(Endpoint::NUCLEOTIDE_INSERTIONS, {{"orderBy", {"insertion"}}, {"limit", {"3"}}}),
      R"("data".filter(true).insertions().order(by:={"sequenceName", "position", "insertedSymbols"}).limit(3))"
   );
}

TEST(LapisQuery, detailsDefaultsToAllMetadataFields) {
   EXPECT_EQ(
      translate(Endpoint::DETAILS, {{"limit", {"1"}}}),
      R"("data".filter(true).project({"primaryKey", "date", "country", "pangoLineage", "age", "qc_value", "test_boolean_column"}).limit(1))"
   );
}

TEST(LapisQuery, rejectsBadRequests) {
   EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"unknownField", {"x"}}}), LapisBadRequest);
   EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"dateFrom", {"xx"}}}), LapisBadRequest);
   EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"age", {"abc"}}}), LapisBadRequest);
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"date", {"2021-01-01"}}, {"dateTo", {"2021-01-01"}}}),
      LapisBadRequest
   );
   EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"pangoLineage", {"B.1."}}}), LapisBadRequest);
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"aminoAcidMutations", {"X:1A"}}}), LapisBadRequest
   );
   EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"variantQuery", {"A123T"}}}), LapisBadRequest);
}

TEST(LapisQuery, quotesIdentifiers) {
   EXPECT_EQ(
      translate(Endpoint::AGGREGATED, {{"orderBy", {"count\"}).filter(true"}}}),
      R"("data".filter(true).group(by:={}, aggs:={"count":=count()}).order(by:={"count""}).filter(true"}))"
   );
}

TEST(LapisQuery, advancedQuerySubsetUsedByLoculus) {
   EXPECT_EQ(
      translate(
         Endpoint::AGGREGATED,
         {{"advancedQuery",
           {"(country.regex='(?i)swi' or primaryKey.regex='(?i)key') and !isNull(age)"}}}
      ),
      R"("data".filter(((("country".like('(?i)swi')) || ("primaryKey".like('(?i)key'))) && !(isNull("age")))).group(by:={}, aggs:={"count":=count()}))"
   );
}

TEST(LapisQuery, advancedQueryPrecedenceAndSequenceLeaves) {
   EXPECT_EQ(
      translate(
         Endpoint::AGGREGATED,
         {{"advancedQuery",
           {"NOT age>=50 AND test_boolean_column=true | [2-of: 241T, S:501Y, ins_123:A]"}}}
      ),
      R"("data".filter(((!("age" >= 50) && ("test_boolean_column" = true)) || nOf(2, {nucleotideEquals(position:=241, symbol:='T', sequenceName:='main'), aminoAcidEquals(position:=501, symbol:='Y', sequenceName:='S'), insertionContains(position:=123, value:='A', sequenceName:='main')}))).group(by:={}, aggs:={"count":=count()}))"
   );
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"advancedQuery", {"(country=x"}}}), LapisBadRequest
   );
}

TEST(LapisQuery, advancedQueryMaybeOnlyWrapsMutations) {
   EXPECT_NO_THROW(translate(Endpoint::AGGREGATED, {{"advancedQuery", {"MAYBE(S:501Y)"}}}));
   for (const auto* query : {
           "MAYBE(country=x)",
           "MAYBE(country.regex='x')",
           "MAYBE(date>=2021-01-01)",
           "MAYBE(isNull(age))",
        }) {
      EXPECT_THROW(translate(Endpoint::AGGREGATED, {{"advancedQuery", {query}}}), LapisBadRequest)
         << query;
   }
}

TEST(LapisQuery, sequencesProjectHeaderFieldsAndSequenceColumns) {
   const auto schema = testSchema();
   const auto request = parseRequest(
      Endpoint::UNALIGNED_NUCLEOTIDE_SEQUENCES,
      {
         {.key = "fastaHeaderTemplate", .values = {"{primaryKey}|{COUNTRY}"}},
         {.key = "limit", .values = {"2"}},
      },
      schema
   );
   EXPECT_EQ(
      toSaneQl(request, schema),
      R"("data".filter(true).project({"primaryKey", "country", "unaligned_main"}).limit(2))"
   );
   EXPECT_THROW(
      parseRequest(Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES, {}, schema, {.route_sequence = "main"}),
      rhydb_app::lapis::LapisNotFound
   );
   EXPECT_THROW(
      parseRequest(
         Endpoint::ALIGNED_AMINO_ACID_SEQUENCES, {{"fastaHeaderTemplate", {"{.segment}"}}}, schema
      ),
      LapisBadRequest
   );
}

// NOLINTNEXTLINE(readability-function-cognitive-complexity)
TEST(LapisQuery, boundsHostileInput) {
   const auto many = [](const std::string& unit, size_t count) {
      std::string result;
      result.reserve(unit.size() * count);
      for (size_t i = 0; i < count; ++i) {
         result += unit;
      }
      return result;
   };
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"advancedQuery", {many("(", 20000) + "age=1"}}}),
      LapisBadRequest
   );
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"advancedQuery", {many("!", 200000) + "age=1"}}}),
      LapisBadRequest
   );
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"advancedQuery", {many("maybe(", 20000) + "A1T"}}}),
      LapisBadRequest
   );
   EXPECT_NO_THROW(translate(
      Endpoint::AGGREGATED, {{"advancedQuery", {many("(", 50) + "age=1" + many(")", 50)}}}
   ));
   EXPECT_THROW(
      translate(
         Endpoint::AGGREGATED, {{"nucleotideMutations", {"MAYBE(" + many("A", 200000) + ")"}}}
      ),
      LapisBadRequest
   );
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"nucleotideMutations", {many("x", 200000) + ":A123T"}}}),
      LapisBadRequest
   );
   EXPECT_THROW(
      translate(Endpoint::AGGREGATED, {{"aminoAcidMutations", {many("x", 200000) + ":A123T"}}}),
      LapisBadRequest
   );
   EXPECT_NO_THROW(
      translate(Endpoint::AGGREGATED, {{"nucleotideInsertions", {"ins_22:" + many("A", 20000)}}})
   );
   EXPECT_NO_THROW(
      translate(Endpoint::AGGREGATED, {{"aminoAcidInsertions", {"ins_S:22:" + many("A", 20000)}}})
   );
   EXPECT_THROW(
      translate(
         Endpoint::ALIGNED_NUCLEOTIDE_SEQUENCES,
         {{"fastaHeaderTemplate", {"{" + many("a", 200000) + "}"}}}
      ),
      LapisBadRequest
   );
}

TEST(LapisQuery, fastaPlaceholders) {
   const auto placeholders = rhydb_app::lapis::fastaPlaceholders("x{a}{}{b{c}d}");
   ASSERT_EQ(placeholders.size(), 2);
   EXPECT_EQ(placeholders[0].name, "a");
   EXPECT_EQ(placeholders[0].offset, 1);
   EXPECT_EQ(placeholders[1].name, "b{c");
   EXPECT_EQ(placeholders[1].length, 5);
}

// A table other than `data` (here with a hyphenated name, as Loculus organism keys) has prefixed
// lineage tables: the filter names them explicitly instead of using `lineage(...)`.
TEST(LapisQuery, lineageFiltersOfAPrefixedTable) {
   const LapisSchema schema{
      .table = "ebola-sudan",
      .primary_key = "accession",
      .metadata =
         {
            {.name = "accession", .type = FieldType::STRING},
            {
               .name = "lineage",
               .type = FieldType::STRING,
               .is_lineage = true,
               .lineage_table = "ebola-sudan_lineage",
            },
         },
      .nucleotide_sequences = {"main"},
      .genes = {},
   };
   const auto query = toSaneQl(
      parseRequest(
         Endpoint::AGGREGATED, {{.key = "lineage", .values = {"B.1*", "A", "C.*"}}}, schema
      ),
      schema
   );
   EXPECT_EQ(
      query,
      R"("ebola-sudan".filter(("lineage".in(cladeOf(lineageEdges("ebola-sudan_lineage", "ebola-sudan_lineage_aliases"), 'B.1')) || "lineage".lineageFromTables('A', "ebola-sudan_lineage", "ebola-sudan_lineage_aliases", includeSublineages:=false) || "lineage".in(cladeOf(lineageEdges("ebola-sudan_lineage", "ebola-sudan_lineage_aliases"), 'C')))).group(by:={}, aggs:={"count":=count()}))"
   );
}

TEST(LapisQuery, quotesHyphenatedTableNames) {
   const LapisSchema schema{
      .table = "cchf-multi-ref",
      .primary_key = "accession",
      .metadata = {{.name = "accession", .type = FieldType::STRING}},
      .nucleotide_sequences = {"L", "M", "S"},
      .genes = {"RdRp"},
   };
   EXPECT_EQ(
      toSaneQl(parseRequest(Endpoint::DETAILS, {{"accession", {"x"}}}, schema), schema),
      R"("cchf-multi-ref".filter(("accession" = 'x')).project({"accession"}))"
   );
   EXPECT_EQ(
      toSaneQl(parseRequest(Endpoint::NUCLEOTIDE_INSERTIONS, {}, schema), schema),
      R"("cchf-multi-ref".filter(true).insertions())"
   );
}
