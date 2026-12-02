#include <nlohmann/json.hpp>

#include "rhydb/test/query_fixture.test.h"

namespace {
using rhydb::ReferenceGenomes;
using rhydb::test::QueryTestData;
using rhydb::test::QueryTestScenario;

const nlohmann::json MAIN_SEQUENCE = {
   {"sequence", "ATCG"},
   {"insertions", nlohmann::json::array()},
};

// Per country: Switzerland has two complete rows, Germany one complete row and one row that is null
// in every numeric, boolean and date column, France only such a null row, and one row has no
// country at all. `reads` exceeds the int32 range, and the float values are exactly representable
// so their sums print without rounding ambiguity.
const std::vector<nlohmann::json> DATA = {
   {
      {"primaryKey", "id_0"},
      {"country", "Switzerland"},
      {"age", 5},
      {"reads", 3000000000},
      {"coverage", 0.5},
      {"vaccinated", true},
      {"date", "2021-03-01"},
      {"main", MAIN_SEQUENCE},
   },
   {
      {"primaryKey", "id_1"},
      {"country", "Switzerland"},
      {"age", 7},
      {"reads", 3000000000},
      {"coverage", 1.25},
      {"vaccinated", false},
      {"date", "2021-01-01"},
      {"main", MAIN_SEQUENCE},
   },
   {
      {"primaryKey", "id_2"},
      {"country", "Germany"},
      {"age", nullptr},
      {"reads", nullptr},
      {"coverage", nullptr},
      {"vaccinated", nullptr},
      {"date", nullptr},
      {"main", MAIN_SEQUENCE},
   },
   {
      {"primaryKey", "id_3"},
      {"country", "Germany"},
      {"age", 10},
      {"reads", 1},
      {"coverage", 2.0},
      {"vaccinated", true},
      {"date", "2021-02-01"},
      {"main", MAIN_SEQUENCE},
   },
   {
      {"primaryKey", "id_4"},
      {"country", nullptr},
      {"age", 1},
      {"reads", 2},
      {"coverage", 0.25},
      {"vaccinated", false},
      {"date", "2021-04-01"},
      {"main", MAIN_SEQUENCE},
   },
   {
      {"primaryKey", "id_5"},
      {"country", "France"},
      {"age", nullptr},
      {"reads", nullptr},
      {"coverage", nullptr},
      {"vaccinated", nullptr},
      {"date", nullptr},
      {"main", MAIN_SEQUENCE},
   },
};

const auto DATABASE_CONFIG =
   R"(
schema:
  instanceName: "dummy name"
  metadata:
    - name: "primaryKey"
      type: "string"
    - name: "country"
      type: "string"
    - name: "age"
      type: "int"
    - name: "reads"
      type: "int64"
    - name: "coverage"
      type: "float"
    - name: "vaccinated"
      type: "boolean"
    - name: "date"
      type: "date"
  primaryKey: "primaryKey"
)";

const QueryTestData TEST_DATA{
   .ndjson_input_data = DATA,
   .database_config = DATABASE_CONFIG,
   .reference_genomes = ReferenceGenomes{{{"main", "ATCG"}}, {}},
   .without_unaligned_sequences = true,
};

const QueryTestScenario SUM_WITHOUT_GROUPS = {
   .name = "SUM_WITHOUT_GROUPS",
   .query = "data.group(by:={}, aggs:={total:=sum(age)})",
   .expected_query_result = nlohmann::json::parse(R"([{"total": 23}])"),
};

// Null values are skipped; France has no non-null age, so its sum is null. The row without a
// country forms its own group, which the ascending order lists first.
const QueryTestScenario SUM_INT32_PER_GROUP = {
   .name = "SUM_INT32_PER_GROUP",
   .query = "data.group(by:={country}, aggs:={total:=sum(age)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "total": 1},
      {"country": "France", "total": null},
      {"country": "Germany", "total": 10},
      {"country": "Switzerland", "total": 12}
   ])"),
};

const QueryTestScenario SUM_INT64_PER_GROUP = {
   .name = "SUM_INT64_PER_GROUP",
   .query = "data.group(by:={country}, aggs:={total:=sum(reads)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "total": 2},
      {"country": "France", "total": null},
      {"country": "Germany", "total": 1},
      {"country": "Switzerland", "total": 6000000000}
   ])"),
};

const QueryTestScenario SUM_FLOAT_PER_GROUP = {
   .name = "SUM_FLOAT_PER_GROUP",
   .query = "data.group(by:={country}, aggs:={total:=sum(coverage)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "total": 0.25},
      {"country": "France", "total": null},
      {"country": "Germany", "total": 2.0},
      {"country": "Switzerland", "total": 1.75}
   ])"),
};

// count() counts every row of the group, including those whose summed column is null.
const QueryTestScenario SUM_AND_COUNT_TOGETHER = {
   .name = "SUM_AND_COUNT_TOGETHER",
   .query =
      "data.group(by:={country}, aggs:={count:=count(), age_total:=sum(age), "
      "reads_total:=sum(reads)})"
      ".order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "count": 1, "age_total": 1, "reads_total": 2},
      {"country": "France", "count": 1, "age_total": null, "reads_total": null},
      {"country": "Germany", "count": 2, "age_total": 10, "reads_total": 1},
      {"country": "Switzerland", "count": 2, "age_total": 12, "reads_total": 6000000000}
   ])"),
};

const QueryTestScenario SUM_OF_MAPPED_COLUMN = {
   .name = "SUM_OF_MAPPED_COLUMN",
   .query = "data.map({years := age}).group(by:={}, aggs:={total:=sum(years)})",
   .expected_query_result = nlohmann::json::parse(R"([{"total": 23}])"),
};

// Without `by` columns there is always one result row; with no rows to sum it holds null (while
// count() is 0).
const QueryTestScenario SUM_OVER_NO_ROWS = {
   .name = "SUM_OVER_NO_ROWS",
   .query = "data.filter(country = 'Italy').group(by:={}, aggs:={count:=count(), total:=sum(age)})",
   .expected_query_result = nlohmann::json::parse(R"([{"count": 0, "total": null}])"),
};

const QueryTestScenario SUM_OVER_NO_ROWS_PER_GROUP = {
   .name = "SUM_OVER_NO_ROWS_PER_GROUP",
   .query = "data.filter(country = 'Italy').group(by:={country}, aggs:={total:=sum(age)})",
   .expected_query_result = nlohmann::json::array(),
};

const QueryTestScenario SUM_OF_STRING_COLUMN = {
   .name = "SUM_OF_STRING_COLUMN",
   .query = "data.group(by:={}, aggs:={total:=sum(country)})",
   .expected_error_message =
      "aggregate 'total': sum requires a numeric (int, int64 or float) column, but 'country' has "
      "type STRING",
};

const QueryTestScenario SUM_WITHOUT_COLUMN = {
   .name = "SUM_WITHOUT_COLUMN",
   .query = "data.group(by:={}, aggs:={total:=sum()})",
   .expected_error_message =
      "aggregate 'total': sum expects exactly one column argument, e.g. sum(age)",
};

const QueryTestScenario SUM_OF_TWO_COLUMNS = {
   .name = "SUM_OF_TWO_COLUMNS",
   .query = "data.group(by:={}, aggs:={total:=sum(age, reads)})",
   .expected_error_message =
      "aggregate 'total': sum expects exactly one column argument, e.g. sum(age)",
};

const QueryTestScenario SUM_OF_UNKNOWN_COLUMN = {
   .name = "SUM_OF_UNKNOWN_COLUMN",
   .query = "data.group(by:={}, aggs:={total:=sum(weight)})",
   .expected_error_message = "source column weight is not present in the input's output schema",
};

// executes a full count(*) on a non-collapsible table scan (unionAll of two identical tables)
// makes sure that an "empty" table scan executes correctly
// (since the group by requires no columns, no columns should be read by the table scan)
const QueryTestScenario COUNT_NON_COLLAPSIBLE_TABLE_SCAN = {
   .name = "COUNT_NON_COLLAPSIBLE_TABLE_SCAN",
   .query =
      "unionall(reference_genomes, reference_genomes).group(by:={}, aggs:={count := count()})",
   .expected_query_result = nlohmann::json::parse(R"([{"count": 2}])"),
};

const QueryTestScenario COUNT_STAR_WITH_CUSTOM_NAME = {
   .name = "COUNT_STAR_WITH_CUSTOM_NAME",
   .query = "data.group(by:={}, aggs:={n := count()})",
   .expected_query_result = nlohmann::json::parse(R"([{"n": 6}])"),
};

const QueryTestScenario COUNT_PER_GROUP_WITH_CUSTOM_NAME = {
   .name = "COUNT_PER_GROUP_WITH_CUSTOM_NAME",
   .query = "data.group(by:={country}, aggs:={n := count()}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "n": 1},
      {"country": "France", "n": 1},
      {"country": "Germany", "n": 2},
      {"country": "Switzerland", "n": 2}
   ])"),
};

// count(column) only counts the rows whose value in the column is not null, unlike count()
const QueryTestScenario COUNT_COLUMN_PER_GROUP = {
   .name = "COUNT_COLUMN_PER_GROUP",
   .query =
      "data.group(by:={country}, aggs:={n:=count(), with_age:=count(age), "
      "with_coverage:=count(coverage)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "n": 1, "with_age": 1, "with_coverage": 1},
      {"country": "France", "n": 1, "with_age": 0, "with_coverage": 0},
      {"country": "Germany", "n": 2, "with_age": 1, "with_coverage": 1},
      {"country": "Switzerland", "n": 2, "with_age": 2, "with_coverage": 2}
   ])"),
};

const QueryTestScenario COUNT_COLUMN_WITHOUT_GROUPS = {
   .name = "COUNT_COLUMN_WITHOUT_GROUPS",
   .query = "data.group(by:={}, aggs:={with_country:=count(country), with_reads:=count(reads)})",
   .expected_query_result = nlohmann::json::parse(R"([{"with_country": 5, "with_reads": 4}])"),
};

const QueryTestScenario COUNT_COLUMN_OVER_NO_ROWS = {
   .name = "COUNT_COLUMN_OVER_NO_ROWS",
   .query = "data.filter(country = 'Italy').group(by:={}, aggs:={with_age:=count(age)})",
   .expected_query_result = nlohmann::json::parse(R"([{"with_age": 0}])"),
};

const QueryTestScenario COUNT_OF_TWO_COLUMNS = {
   .name = "COUNT_OF_TWO_COLUMNS",
   .query = "data.group(by:={}, aggs:={n:=count(age, reads)})",
   .expected_error_message =
      "aggregate 'n': count expects no argument or exactly one column argument, e.g. count() or "
      "count(age)",
};

const QueryTestScenario COUNT_OF_UNKNOWN_COLUMN = {
   .name = "COUNT_OF_UNKNOWN_COLUMN",
   .query = "data.group(by:={}, aggs:={n:=count(weight)})",
   .expected_error_message = "source column weight is not present in the input's output schema",
};

// Null values are skipped; France has no non-null value, so its extrema are null
const QueryTestScenario MIN_MAX_PER_GROUP = {
   .name = "MIN_MAX_PER_GROUP",
   .query =
      "data.group(by:={country}, aggs:={youngest:=min(age), oldest:=max(age), "
      "least_reads:=min(reads), max_coverage:=max(coverage)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "youngest": 1, "oldest": 1, "least_reads": 2, "max_coverage": 0.25},
      {"country": "France", "youngest": null, "oldest": null, "least_reads": null, "max_coverage": null},
      {"country": "Germany", "youngest": 10, "oldest": 10, "least_reads": 1, "max_coverage": 2.0},
      {"country": "Switzerland", "youngest": 5, "oldest": 7, "least_reads": 3000000000, "max_coverage": 1.25}
   ])"),
};

const QueryTestScenario MIN_MAX_OF_STRING_COLUMN = {
   .name = "MIN_MAX_OF_STRING_COLUMN",
   .query = "data.group(by:={}, aggs:={first:=min(country), last:=max(country)})",
   .expected_query_result =
      nlohmann::json::parse(R"([{"first": "France", "last": "Switzerland"}])"),
};

// false < true; Switzerland has both values, so its extrema differ
const QueryTestScenario MIN_MAX_OF_BOOL_COLUMN = {
   .name = "MIN_MAX_OF_BOOL_COLUMN",
   .query =
      "data.group(by:={country}, aggs:={min_vaccinated:=min(vaccinated), "
      "max_vaccinated:=max(vaccinated)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "min_vaccinated": false, "max_vaccinated": false},
      {"country": "France", "min_vaccinated": null, "max_vaccinated": null},
      {"country": "Germany", "min_vaccinated": true, "max_vaccinated": true},
      {"country": "Switzerland", "min_vaccinated": false, "max_vaccinated": true}
   ])"),
};

const QueryTestScenario MAX_WITHOUT_COLUMN = {
   .name = "MAX_WITHOUT_COLUMN",
   .query = "data.group(by:={}, aggs:={oldest:=max()})",
   .expected_error_message =
      "aggregate 'oldest': max expects exactly one column argument, e.g. max(age)",
};

// Without id_1, every group has at most one non-null value per column, so any() has only one value
// to pick. Null values are skipped.
const QueryTestScenario ANY_PER_GROUP = {
   .name = "ANY_PER_GROUP",
   .query =
      "data.filter(primaryKey <> 'id_1').group(by:={country}, aggs:={age:=any(age), "
      "reads:=any(reads), coverage:=any(coverage), vaccinated:=any(vaccinated), "
      "date:=any(date)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "age": 1, "reads": 2, "coverage": 0.25, "vaccinated": false, "date": "2021-04-01"},
      {"country": "France", "age": null, "reads": null, "coverage": null, "vaccinated": null, "date": null},
      {"country": "Germany", "age": 10, "reads": 1, "coverage": 2.0, "vaccinated": true, "date": "2021-02-01"},
      {"country": "Switzerland", "age": 5, "reads": 3000000000, "coverage": 0.5, "vaccinated": true, "date": "2021-03-01"}
   ])"),
};

const QueryTestScenario ANY_OF_STRING_PER_GROUP = {
   .name = "ANY_OF_STRING_PER_GROUP",
   .query =
      "data.filter(primaryKey <> 'id_1' && primaryKey <> 'id_3')"
      ".group(by:={country}, aggs:={key:=any(primaryKey)}).order(by:={country})",
   .expected_query_result = nlohmann::json::parse(R"([
      {"country": null, "key": "id_4"},
      {"country": "France", "key": "id_5"},
      {"country": "Germany", "key": "id_2"},
      {"country": "Switzerland", "key": "id_0"}
   ])"),
};

const QueryTestScenario ANY_WITHOUT_GROUPS = {
   .name = "ANY_WITHOUT_GROUPS",
   .query =
      "data.filter(country = 'Germany').group(by:={}, aggs:={country:=any(country), "
      "age:=any(age), coverage:=any(coverage), vaccinated:=any(vaccinated), date:=any(date)})",
   .expected_query_result = nlohmann::json::parse(
      R"([{"country": "Germany", "age": 10, "coverage": 2.0, "vaccinated": true, "date": "2021-02-01"}])"
   ),
};

const QueryTestScenario ANY_OVER_NO_ROWS = {
   .name = "ANY_OVER_NO_ROWS",
   .query = "data.filter(country = 'Italy').group(by:={}, aggs:={count:=count(), age:=any(age)})",
   .expected_query_result = nlohmann::json::parse(R"([{"count": 0, "age": null}])"),
};

const QueryTestScenario ANY_OF_TWO_COLUMNS = {
   .name = "ANY_OF_TWO_COLUMNS",
   .query = "data.group(by:={}, aggs:={a:=any(age, reads)})",
   .expected_error_message =
      "aggregate 'a': any expects exactly one column argument, e.g. any(age)",
};

}  // namespace

QUERY_TEST(
   AggregateAny,
   TEST_DATA,
   ::testing::Values(
      ANY_PER_GROUP,
      ANY_OF_STRING_PER_GROUP,
      ANY_WITHOUT_GROUPS,
      ANY_OVER_NO_ROWS,
      ANY_OF_TWO_COLUMNS
   )
);

QUERY_TEST(
   AggregateMinMax,
   TEST_DATA,
   ::testing::Values(
      MIN_MAX_PER_GROUP,
      MIN_MAX_OF_STRING_COLUMN,
      MIN_MAX_OF_BOOL_COLUMN,
      MAX_WITHOUT_COLUMN
   )
);

QUERY_TEST(
   AggregateSum,
   TEST_DATA,
   ::testing::Values(
      SUM_WITHOUT_GROUPS,
      SUM_INT32_PER_GROUP,
      SUM_INT64_PER_GROUP,
      SUM_FLOAT_PER_GROUP,
      SUM_AND_COUNT_TOGETHER,
      SUM_OF_MAPPED_COLUMN,
      SUM_OVER_NO_ROWS,
      SUM_OVER_NO_ROWS_PER_GROUP,
      SUM_OF_STRING_COLUMN,
      SUM_WITHOUT_COLUMN,
      SUM_OF_TWO_COLUMNS,
      SUM_OF_UNKNOWN_COLUMN,
      COUNT_NON_COLLAPSIBLE_TABLE_SCAN
   )
);

QUERY_TEST(
   AggregateCount,
   TEST_DATA,
   ::testing::Values(
      COUNT_STAR_WITH_CUSTOM_NAME,
      COUNT_PER_GROUP_WITH_CUSTOM_NAME,
      COUNT_COLUMN_PER_GROUP,
      COUNT_COLUMN_WITHOUT_GROUPS,
      COUNT_COLUMN_OVER_NO_ROWS,
      COUNT_OF_TWO_COLUMNS,
      COUNT_OF_UNKNOWN_COLUMN
   )
);
