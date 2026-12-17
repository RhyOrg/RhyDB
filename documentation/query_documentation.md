# RhyDB Query Documentation

All queries are sent to the `/query` endpoint as a plain-text request body containing a RhyQL expression.

RhyQL is the query language of RhyDB. It is based on [SaneQL](https://www.cidrdb.org/cidr2024/papers/p48-neumann.pdf)
(Neumann and Leis, CIDR 2024), and extends it with functions for genomic data such as mutation, insertion and
lineage filters.

The response is NDJSON by default (`application/x-ndjson`), or Apache Arrow IPC if the client sends `Accept: application/vnd.apache.arrow.stream`.

## Query Structure

A query is a **pipeline** of operators chained with `.method()` syntax, starting from a table name:

```
tableName
  .operator1(...)
  .operator2(...)
```

The table holding the sequences and their metadata is named `data`.

Additional tables exist for columns with a lineage definition: each such column gets a companion
table named after the column, holding the edges of its lineage tree, and one named after the column
with an `_aliases` suffix, holding its aliases. These are queried like any other table — see
[lineage_definitions.md](lineage_definitions.md#lineage-relation-tables) for their schema.

Some tables are **built-in**: every database contains them, so queries can always rely on their
presence. Otherwise they behave like any other table, except that `view_definitions` can only be
changed with `createView` and `dropView`. The built-in tables are:

- `reference_genomes`: the reference sequences from `reference_genomes.json`, one row per
  sequence — see [input_format.md](input_format.md#reference_genomesjson) for its schema.
- `lineage_definitions`: the lineage definition files, one row per column with a lineage
  definition — see [lineage_definitions.md](lineage_definitions.md#lineage-definitions-table) for
  its schema.
- `view_definitions`: the [views](#views), one row per view, with the string columns `name` (the
  primary key) and `query` (the RhyQL source of the view's query). It can only be changed with
  `createView` and `dropView`.

A query can also start from a [view](#views), a named query stored in the database, which is used
like a table.

### Tabular data model

Every operator takes a table as input and produces a table as output. Internally these tables are Apache Arrow record batches; externally they are streamed as NDJSON or Arrow IPC. The **response schema** — which fields are returned and their types — is always the output schema of the **last operator** in the pipeline.

Simple example — count all sequences from Switzerland:

```
data
  .filter(country = 'Switzerland')
  .group(by:={}, aggs:={count:=count()})
```

`filter` is schema-preserving; `group` is last and schema-defining, so the response is `{"count": <integer>}`.

## Language Basics

### Literals

| Type    | Syntax                                      | Example                        |
|---------|---------------------------------------------|--------------------------------|
| String  | single-quoted                               | `'Switzerland'`                |
| Integer | bare number                                 | `42`                           |
| Float   | decimal                                     | `3.14`                         |
| Boolean | `true` / `false`                            | `true`                         |
| Null    | `null`                                      | `null`                         |
| Date    | `'YYYY-MM-DD'::date`                        | `'2021-03-15'::date`           |
| Timestamp | `'YYYY-MM-DDThh:mm:ssZ'::timestamp`       | `'2021-03-15T09:03:15Z'::timestamp` |
| Set     | `{elem1, elem2, ...}`                       | `{'A', 'B', 'C'}`              |
| Record  | `{field1 := value1, field2 := value2, ...}` | `{x := 'A', y := 'B', z := 3}` |
| Table   | `table({{col1 := v, ...}, {v, ...}, ...})`  | `table({{a := 1, b := 2}, {3, 4}})` |

Queries must be valid UTF-8; a leading byte order mark is ignored.
Any Unicode white space (e.g. the non-breaking space) separates tokens.

### Boolean Operators

| Operator | Meaning |
|----------|---------|
| `&&` | logical AND |
| `\|\|` | logical OR |
| `!expr` | logical NOT |
| `(expr)` | grouping |

### Comparison Operators

| Operator | Meaning | Supported column types |
|----------|---------|------------------------|
| `=` | equals | all |
| `<>` | not equals | all |
| `<`, `<=`, `>`, `>=` | ordering | int32, int64, float, date, timestamp, string (lexicographic), binary (byte-wise lexicographic) |

Notes:
- One side must be a column identifier; the other a literal value. The column may
  be on either side (`age > 30` equals `30 < age`).
- The literal operand must **not** be `null`; use `isNull()` or `isNotNull()` instead.
- To compare so that nulls are equal to each other, use [`is()`](#isleft-right) instead of `=`.
- Ordering operators are **not** supported for boolean columns.
- Comparisons **exclude** null values: a null cell never matches any comparison,
  including `<>`. So `country <> 'Germany'` does not return rows where `country`
  is null.
- Negating a comparison does not return null values either: `!(country = 'Germany')`
  returns the same rows as `country <> 'Germany'`. To also keep the rows where
  `country` is null, add them explicitly:
  `!(country = 'Germany') || country.isNull()`.
- String ordering is lexicographic and applies to both plain and
  dictionary-encoded string columns.
- A `binary` column is compared to a binary literal, written as a cast of a string, e.g.
  `payload = 'ACGT'::binary`. Comparing it to a string literal is an error.
- A `timestamp` is compared with a `timestamp`, e.g. `t > '2021-03-15T00:00:00Z'::timestamp`.
  Comparing it with a string is an error.

Examples:
```
country = 'Germany'
age > 30
date <= '2021-12-31'::date
!qc_value.isNull()
```

### Type Casts

`expr::type` converts a value to another type, e.g. `age::float` or `'2021-03-15'::date`. It
applies to any expression and can be chained (`age::string::int64`).

Type names are those of the database config: `string`, `date`, `boolean`, `int32`, `int64`,
`float`, `binary` (`int` is an alias of `int32`), and additionally `timestamp`, which is not a type of
database columns. Dictionary-encoded columns cast like plain ones.

| From                      | To                                           |
|---------------------------|----------------------------------------------|
| `int32`, `int64`, `float` | each other, and `string`                     |
| `date`, `boolean`         | `string`                                     |
| `string`                  | `int32`, `int64`, `float`, `date`, `timestamp`, `boolean`, `binary` |
| `binary`                  | `string`                                     |
| `timestamp`               | `int64`                                      |

Every other combination is an error, e.g. `date::int32` or `boolean::int32`. Casting to the
type an expression already has does nothing.

Rules:
- A `null` value stays `null`. `null::type` is a null of that type, e.g. `null::int32`.
- There is no rounding or truncation: a value that does not fit the target type is an error,
  e.g. `3.7::int32` or `3000000000::int32`.
- Strings are parsed strictly: no surrounding whitespace, `'5'::int32` works but `'5.0'::int32`
  does not. A date must be exactly `YYYY-MM-DD`, and a boolean exactly `true` or `false`.
- Casting a number to a string gives its plain decimal form, e.g. `5::string` is `'5'`.
- A `timestamp` is a point in time with microsecond resolution. A string is cast to it as
  `YYYY-MM-DDThh:mm:ss[.ffffff]Z` (the `T` can also be a space, the seconds can be left out, and
  up to six fractional digits are allowed). The time zone is required: it is `Z` or an offset
  such as `+01:00`, and the timestamp is converted to UTC. A string without a time zone, or
  with only a date, is an error.
- A `timestamp` cast to `int64` is the number of microseconds since 1970-01-01T00:00:00Z.
- Casting between `string` and `binary` keeps the bytes: `'foo'::binary` is the three bytes of
  `foo` (not a base64 decoding), and a binary value cast to a string must be valid UTF-8.
- A cast of a literal is evaluated when the query is read, so it can be used wherever a
  literal is required, e.g. `date > '2021-12-31'::date` or `age = '42'::int32`. An invalid
  literal is a query error with its position.

Limitations:
- A cast on a column cannot be used in a `filter()` that is applied directly to a table, e.g.
  `data.filter(age::float < 3.5)` or `data.filter(flag::boolean)`. Compute the value first:
  `data.map({age_float := age::float}).filter(age_float < 3.5)`.
- An invalid value in a column (e.g. `'abc'::int32` for a string column) is only detected while the query runs.

### Method Call Syntax

Any function `f(table, arg1, arg2)` can be written as `table.f(arg1, arg2)`. Named arguments use `:=`:

```
pango_lineage.lineage('B.1.1.7', includeSublineages:=true)
```

After the first named argument is given, no more positional arguments are accepted.

### Nesting Limit

A query may be nested at most 100 levels deep.

### Function Definitions

A query may start with definitions of its own functions, using `let` as in SaneQL. A definition is a
function from expressions to an expression: before the query is executed, every call is replaced
with the body of the definition, the arguments substituted for the parameters. Each definition is
followed by a comma:

```
let since := '2021-01-01'::date,
let recent(t table) := t.filter(date >= since),
let inCountries(c expression) := c.in({'Germany', 'Switzerland'}),
data.recent().filter(country.inCountries())
```

A definition `let name(parameter type [:= default], ...) := body,` is called like a builtin
function, binding its arguments positionally or by name; parameters with a default may be omitted.
A default is expanded at each call that omits its parameter, and may refer to the parameters before
it, e.g. `let between(c expression, lo scalar, hi scalar := lo) := c >= lo && c <= hi,`.
A definition without parameters, `let name := body,`, is referenced by its name alone, like `since`
above. Such a definition of a table expression is a view:

```
let recentGermany := data.filter(date >= '2021-01-01'::date && country = 'Germany'),
recentGermany.group(by := {pango_lineage}, aggs := {count := count()})
```

To make such a view available to every query, store it in the database with
[`createView`](#createviewview-symbol-query-expression-replace-bool).

Every parameter must declare its type, which determines what its argument may be and how it is
substituted. (Unlike in SaneQL, a scalar parameter must be declared as `scalar` for now.)

| Type         | Argument                                                     | Substituted                                                        |
|--------------|--------------------------------------------------------------|--------------------------------------------------------------------|
| `table`      | a table expression: a table name or a pipeline               | as written                                                         |
| `expression` | any expression                                               | as written, and resolved where it ends up in the body              |
| `symbol`     | a name                                                       | wherever the parameter is used as a name, also as a record field   |
| `scalar`     | a constant, e.g. `true`, `5` or `'2021-01-01'::date`         | as written                                                         |

An `expression` argument is resolved in the body, so it can refer to the columns of a table that
the body builds. For example, the values of a column that occur more than `minimum` times:

```
let frequent(t table, c symbol, minimum scalar := 1) :=
   t.group(by := {c}, aggs := {n := count()}).filter(n > minimum).projectout({n}),
data.frequent(country, minimum := 100)
```

A definition sees only the definitions before it, so definitions cannot be recursive. A definition
shadows a builtin function of the same name. Errors in the expansion of a call are reported at the
position of the call.

`let` is a keyword, so a column or table named `let` must be written as the quoted identifier
`"let"`.

The expansion of a query may be nested at most 200 levels deep, nest at most 100 calls of
definitions in each other, and create at most 1,000,000 expressions.

An error inside an expanded definition names it and its call, e.g.
`in reference(...) at 1:1: table 'reference_genomes' not found in database`, and so does an error
inside a [view](#views), e.g. `in view 'recentGermany' at 1:1: ...`. Nested definitions and views
are named once each, outermost first, in the order in which they call each other, e.g.

```
let g := data.groupBy(by := {missing}, aggs := {n := count()}),
let h := g.limit(1),
h
```

fails with
`in h(...) at 3:1: in g(...) at 3:1: group field 'missing' references unknown column 'missing' at 3:1`.

### Standard Library

These definitions are available in every query. A query's own definition of the same name takes
precedence.

| Definition                                                    | Result                                                                                    |
|---------------------------------------------------------------|-------------------------------------------------------------------------------------------|
| `reference(reference_name, reference_type := 'nucleotide')`   | The sequence of `reference_genomes` with this name and type, as a one-column table `sequence` |
| `lineageEdges(lineages, aliases)`, `lineageEdgesWithRecombinants(lineages, aliases)`, `lineageEdgesWithContainedRecombinants(lineages, aliases)` | The graph of a lineage system as an edge table, see [`cladeOf`](#cladeofedges-lineagename-and-lineage-edges) |
| `cladeOf(edges, lineageName)` | The lineages reachable from `lineageName` in such a graph, see [`cladeOf`](#cladeofedges-lineagename-and-lineage-edges) |
| `groupBy(input, by, aggs)` | Another name for `group(input, by, aggs)` |
| `randomize(input, seed := null)` | The rows of `input` in random order, see [`randomize`](#randomizeseedn) |

```
data.filter(sequence_text.in(reference('main')))
```

The library is defined in `src/rhydb/query_engine/rhyql/stdlib/*.rhyql`.

---

## Pipeline Operations

### `filter(condition)`

Keeps only rows where the boolean `condition` is true. Passes all input columns through unchanged.

```
data.filter(country = 'USA' && age > 30)
```

### `group(by, aggs)`

Aggregates rows, producing counts or other aggregate values. `by` is a set of expressions to group by (`{}` aggregates all rows into a single group); `aggs` is a record literal of named aggregates.

Currently supported aggregate functions:

| Function | Result |
|----------|--------|
| `count()` | The number of rows in the group (an `int64`). |
| `count(column)` | The number of rows in the group whose value in `column` is not null (an `int64`). |
| `sum(column)` | The sum of a numeric column over the rows in the group. Sums of `int32` and `int64` columns are `int64`, sums of `float` columns are `float`. Null values are skipped; a group with no non-null value (or no rows at all, when there are no `by` columns) sums to null. |
| `min(column)` / `max(column)` | The smallest / largest value of a numeric, date, timestamp, string or boolean column over the rows in the group, of the column's type. Null values are skipped; a group with no non-null value is null. |

```
data.group(by:={}, aggs:={count:=count()})
data.group(by:={pango_lineage}, aggs:={count:=count()})
data.group(by:={country, pango_lineage}, aggs:={count:=count()})
data.group(by:={country}, aggs:={count:=count(), total_age:=sum(age)})
data.group(by:={country}, aggs:={count:=count(), with_age:=count(age)})
data.group(by:={}, aggs:={youngest:=min(age), oldest:=max(age)})
data.group(by:={S[10], S[11], S[12]}, aggs:={count:=count()})
data.group(by:={country, date.isoWeek()}, aggs:={count:=count()})
```

**Output:** one row per group, containing the named aggregation fields and the `by` columns. Rows where a `by` column is null form their own group with a null value for that column.

```json lines
{"count": 48, "pango_lineage": "B.1.1.7"}
{"count": 1,  "pango_lineage": null}
```

### `project(expressions)`

Returns only the specified columns. `expressions` is a set of column names (or a single name without braces). At least one column must be kept (an empty projection is rejected).

```
data.project({primary_key, country, date, pango_lineage, qc_value})
data.project(division)
```

Sequence data columns use the naming convention `<sequenceName>` for aligned sequences and `unaligned_<sequenceName>` for unaligned sequences.

**Output:** one row per input row containing only the projected columns. Values reflect the column type: strings, integers, floats, booleans, dates (`"YYYY-MM-DD"` string in ndjson output), timestamps (`"YYYY-MM-DDThh:mm:ss.ffffffZ"` string in UTC in ndjson output, `timestamp[us, UTC]` in Arrow output), binary values (base64-encoded string in ndjson output, raw `large_binary` in Arrow output), or `null`.

```json
{"primary_key": "key_31", "country": "Switzerland", "date": "2021-03-21", "pango_lineage": "B.1.1.7", "qc_value": 0.96}
```

### `projectout(remove)`

The complement of [`project`](#projectexpressions): returns all columns except the specified ones. `remove` is a set of column names (or a single name without braces). All named columns must exist in the input's output schema, and at least one column must remain.

```
data.projectout({date, qc_value})
data.projectout(division)
```

**Output:** one row per input row containing all input columns except the removed ones, in their original order.

### `map(expressions)`

Adds columns to the table. `expressions` is a record of `name := value` assignments. Each value may be a literal (integers, floats, single-quoted strings, or booleans), a field reference, or a call to a non-boolean [scalar function](#scalar-functions) such as [`at`](#atinput-position).

```
data.map({x := 3, label := 'cohort A', active := true, copy := country})
data.map({second_char := primary_key.at(2)})
```

All input columns are passed through unchanged and the new columns are appended. An assignment whose name matches an existing column replaces that column in place.

**Output:** one row per input row containing all input columns plus the assigned columns.
Integer literals become `INT64`, floats become `FLOAT`, single-quoted literals become `STRING`, and `true`/`false` become `BOOL`.

```json
{"primary_key": "key_31", "x": 3, "label": "cohort A", "active": true, "copy": "Switzerland"}
```

### `order(by)`

Sorts results. `by` is a set of sort keys; each key is either a bare name (ascending) or a `asc(name)` / `desc(name)` call. Passes all input columns through unchanged.

```
data.order(by:={primary_key})
data.order(by:={count.desc(), pango_lineage})
data.order(by:={asc(date), desc(age)})
```

### `limit(count)`

Returns at most `count` rows. Must be a positive integer. Passes all input columns through unchanged.

```
data.limit(100)
```

### `offset(count)`

Skips the first `count` rows. Passes all input columns through unchanged.

```
data.order(by:={primary_key}).offset(10).limit(10)
```

### `withOrdinality([as:=name])`

Appends a column holding the 1-based position of each row in its input, so later operators can
reference the row number. The optional `as` argument names the output column (defaults
to `ordinality`). Passes all input columns through unchanged. Fails if the input already has a column
with the chosen name. The rows are numbered densely (1, 2, 3, …, no gaps) in input order.

The numbering is deterministic when the input order is: after a scan, `filter`, `map`, `project`, or
an `order` on a unique key. On an unordered input (for example the result of `group`), the rows are
still numbered densely, but which row receives which number is arbitrary — put an `order` before
`withOrdinality` if a specific numbering is required.

```
data.withOrdinality()
data.order(by:={date}).withOrdinality(as:=row_number)
```

### `randomize([seed:=n])`

Returns rows in random order. An optional integer seed makes the result reproducible. Passes all input columns through unchanged.

```
data.randomize()
data.randomize(seed:=42)
```

Notes:
- Without a seed, the start time of the query is the seed. All calls without a seed in one query (including in subqueries) share it, so rows at the same position in their inputs are ordered the same way. Pass different seeds if the orders must be independent.
- The input must not have a column named `__rhydb_randomize`, which `randomize` uses while ordering.

### `mutations(minProportion:=p [, sequenceNames:={...}] [, fields:={...}])`

Returns nucleotide mutation statistics for the filtered rows. `minProportion` (0.0–1.0) is the minimum frequency threshold. Only valid on a table or direct filters of a table.

```
data.filter(pango_lineage = 'B.1.1.7').mutations(minProportion:=0.05)
data.mutations(minProportion:=0.9, sequenceNames:={main, S})
```

**Output:** one row per mutation meeting the threshold. The field set can be narrowed via `fields:={...}`.

| Field | Type | Description |
|-------|------|-------------|
| `mutationFrom` | string | Reference symbol at this position |
| `mutationTo` | string | Observed symbol (`-` for a deletion) |
| `position` | integer | 1-based position in the sequence |
| `sequenceName` | string | Name of the sequence, e.g. `main` or `S` |
| `proportion` | float | Fraction of covered sequences that carry this mutation |
| `coverage` | integer | Number of sequences with a non-N symbol at this position |
| `count` | integer | Number of sequences carrying this mutation |

```json
{"mutationFrom": "N", "mutationTo": "Y", "position": 501, "sequenceName": "S", "proportion": 0.44086021505376344, "coverage": 93, "count": 41}
```

### `aminoAcidMutations(minProportion:=p [, sequenceNames:={...}] [, fields:={...}])`

Same as `mutations` but for amino acid sequences. Output schema is identical. Only valid on a table or direct filters of a table.

```
data.aminoAcidMutations(minProportion:=0.3, sequenceNames:={S})
```

### `insertions([sequenceNames:={...}])`

Returns nucleotide insertions aggregated by insertion value. Only valid on a table or direct filters of a table.

```
data.insertions()
data.insertions(sequenceNames:={main})
```

**Output:** one row per unique insertion observed across the filtered sequences.

| Field | Type | Description |
|-------|------|-------------|
| `insertedSymbols` | string | The inserted nucleotide sequence |
| `position` | integer | 1-based position after which the insertion occurs (0 = before position 1) |
| `sequenceName` | string | Name of the sequence |
| `count` | integer | Number of sequences carrying this exact insertion |

```json
{"insertedSymbols": "CAGAA", "position": 22204, "sequenceName": "main", "count": 1}
```

### `aminoAcidInsertions([sequenceNames:={...}])`

Same as `insertions` but for amino acid sequences. Output schema is identical. Only valid on a table or direct filters of a table.

```
data.aminoAcidInsertions()
```

### `mostRecentCommonAncestor(column [, printNodesNotInTree:=bool])`

Finds the most recent common ancestor in a phylogenetic tree column for the filtered sequences. Only valid on a table or direct filters of a table.

```
data.filter(country = 'Germany').mostRecentCommonAncestor('usherTree')
```

**Output:** a single row.

| Field | Type | Description |
|-------|------|-------------|
| `mrcaNode` | string | Node ID of the most recent common ancestor |
| `mrcaParent` | string | Parent node ID of the MRCA |
| `mrcaDepth` | integer | Depth of the MRCA in the tree (root = 0) |
| `missingNodeCount` | integer | Number of filtered sequences not found in the tree |
| `missingFromTree` | string | Comma-separated primary keys of sequences not in the tree. Only present when `printNodesNotInTree:=true` |

```json
{"mrcaNode": "NODE_0000072", "mrcaParent": "NODE_0000070", "mrcaDepth": 23, "missingNodeCount": 0}
```

### `phyloSubtree(column [, printNodesNotInTree:=bool] [, contractUnaryNodes:=bool])`

Returns the phylogenetic subtree for the filtered sequences. Only valid on a table or direct filters of a table.

```
data.filter(pango_lineage = 'B.1.1.7').phyloSubtree('usherTree')
```

**Output:** a single row.

| Field | Type | Description |
|-------|------|-------------|
| `subtreeNewick` | string | Newick-format string of the subtree spanning the filtered sequences |
| `missingNodeCount` | integer | Number of filtered sequences not found in the tree |
| `missingFromTree` | string | Comma-separated primary keys of sequences not in the tree. Only present when `printNodesNotInTree:=true` |

```json
{"subtreeNewick": "((key_83:0.00027051)NODE_0000077:3.291e-05,(...)NODE_0000079:1e-06)NODE_0000076;", "missingNodeCount": 0}
```

### `join(left, right, on [, type := ...])`

Combines two pipelines on an equality condition (equi-join). `join` can be called as a standalone function or with piped syntax.

The `on` argument is an equality between a left column and a right column. Multiple key pairs are combined with `&&`; a row pair joins only when all key pairs are equal:

```
join(
  data.project({primaryKey, country}),
  data.map({pk := primaryKey, ctry := country}).project({pk, ctry}),
  primaryKey = pk
)
```

Or equivalently using piped syntax:

```
data.project({primaryKey, country})
  .join(data.map({pk := primaryKey, ctry := country}).project({pk, ctry}), primaryKey = pk)
```

Named arguments are also supported:

```
join(left := <pipeline1>, right := <pipeline2>, on := primaryKey = pk)
```

Multiple equalities:

```
join(<left>, <right>, primaryKey = pk && country = ctry)
```

**Join type:** the optional `type` named argument selects the join kind (default `inner`):

| `type`      | Kept rows                                     | Output columns |
| ----------- | --------------------------------------------- | -------------- |
| `inner`     | matching pairs only (default)                 | left + right   |
| `left`      | all left rows; right null-filled if unmatched | left + right   |
| `right`     | all right rows; left null-filled if unmatched | left + right   |
| `full`      | all rows from both sides, null-filled         | left + right   |
| `leftSemi`  | left rows that have a match                   | left only      |
| `rightSemi` | right rows that have a match                  | right only     |
| `leftAnti`  | left rows without a match                     | left only      |
| `rightAnti` | right rows without a match                    | right only     |

```
join(<left>, <right>, primaryKey = pk, type := left)
```

**Output schema:** the left input's columns followed by the right input's columns (semi/anti joins output only the kept side's columns).

**Restrictions:**

- The two inputs must have disjoint column names. A name occurring on both sides would make column references ambiguous and produce a result with duplicate column names, so such a query is rejected — rename one side (e.g. via `map()`) or drop the duplicates (e.g. via `project()`) before joining.

```
join(
  data.project({primaryKey, country}),
  data.project({primaryKey, country}),
  primaryKey = primaryKey
)
```

  fails because `primaryKey` and `country` are present in both inputs; give the two sides distinct names instead (`primaryKey = pk`).

- `filter()` above a `join()` is applied to the join output rather than pushed into an input, because pushing into an input is not semantics-preserving in general (for example, pushing into the null-supplying side of an outer join would keep null-extended rows that the predicate should have removed). The predicate must have an Arrow translation (bitmap-only predicates such as `hasMutation()` do not); to filter on such a predicate, apply it to a join input instead:

```
join(
  data.filter(country='CH').project({primaryKey, country}),
  data.map({pk := primaryKey}).project({pk}),
  primaryKey = pk
)
```

**Output:** the joined rows. The order of rows is not guaranteed; use `order(...)` for a deterministic order.

### `unionall(left, right)`

Concatenates the output of two pipelines. `unionall` can be called as a standalone function or with piped syntax:

Both inputs must have the same schema (same column names, types, and order).

All rows from both inputs are included — duplicates are preserved (UNION ALL, not UNION).

```
unionall(
  data.filter(division='Aargau').project({division}),
  data.filter(division='Bern').project({division})
)
```

Or equivalently using piped syntax:

```
data.filter(division='Aargau').project({division})
  .unionall(data.filter(division='Bern').project({division}))
```

Named arguments are also supported:

```
unionall(left := <pipeline1>, right := <pipeline2>)
```

The result can be piped into downstream operators:

```
unionall(
  data.filter(division='Aargau').project({division}),
  data.filter(division='Bern').project({division})
).group(by:={division}, aggs:={count:=count()})
 .order(by:={asc(division)})
```

`unionall` calls can be nested:

```
unionall(
  unionall(pipelineA, pipelineB),
  unionall(pipelineC, pipelineD)
)
```

**Restrictions:**

- `mutations()`, `aminoAcidMutations()`, `insertions()`, and similar operators that require a table scan cannot be applied to the result of a `unionall`. They can however be used inside each child.

Filters above a `unionall` are automatically pushed into both children:

```
unionall(
  data.project({primaryKey, country}),
  data.project({primaryKey, country})
).filter(country='CH')
```

is equivalent to:

```
unionall(
  data.filter(country='CH').project({primaryKey, country}),
  data.filter(country='CH').project({primaryKey, country})
)
```

**Output:** all rows from both inputs. The order of rows is not guaranteed.

### `schema()`

Describes the output schema of whatever it is applied to — a table or the result of any pipeline.
It does not read or return any data; it only reports the fields that the input would produce.

```
data.schema()
data.filter(country='CH').group(by:={age}, aggs:={count:=count()}).schema()
data.mutations(minProportion:=0.1).schema()
```

**Output:** one row per field of the described result, with two columns:

| Field       | Type   | Description                                                                                          |
|-------------|--------|------------------------------------------------------------------------------------------------------|
| `fieldName` | string | Name of the field                                                                                    |
| `type`      | string | Type of the field (e.g. `STRING`, `INT32`, `INT64`, `DATE32`, `BOOL`, `FLOAT`, `BINARY`, `TIMESTAMP`, `DICTIONARY_ENCODED(STRING)`) |

```json lines
{"fieldName": "age", "type": "INT32"}
{"fieldName": "count", "type": "INT64"}
```

`schema()` produces an ordinary two-column relation,
so operators such as `project`, `map`, `order` and `limit` can be chained after it.

`schema()` is a *pipeline breaker*: like `group`, `mutations` and `insertions`, it produces a new result relation instead of forwarding its child's rows.

**Limitation:** sequence columns are reported with type `STRING`.
When a sequence column is read into a pipeline it is decompressed to a string before `schema()` observes it,
so nucleotide and amino acid sequences cannot be distinguished from ordinary strings at this point.

### `tables()`

Lists all tables in the database. It takes no arguments and is called as a top-level function
(not chained onto a table). It does not list [views](#views); `view_definitions.project({name})`
does.

```
tables()
```

**Output:** one row per table, with a single column:

| Field       | Type   | Description        |
|-------------|--------|--------------------|
| `tableName` | string | Name of the table  |

```json
{"tableName": "myTable"}
```

`tables()` produces an ordinary relation, so operators such as `filter` and `limit` can be chained after it.

### `table(rows)`

Produces a fixed, inline table written directly in the query. It takes no input and is called as a
top-level function (not chained onto a table).

```
table({{a := 1, b := 2}, {3, 4}})
```

produces

| a | b |
|---|---|
| 1 | 2 |
| 3 | 4 |

- `rows` is a set of rows wrapped in an outer set.
- The **first row names the columns** with a record (`{a := 1, b := 2}`), fixing the column names,
  count, and order.
- **Every later row is positional** (`{3, 4}`) and must have the same number of values as the first
  row.
- A cell can be any constant expression: a literal, a cast such as `'2023-01-01'::date` or
  `null::int32`, or a scalar function call such as `concat('a', 'b')`. A cell may not reference a
  column.
- **The first row fixes each column's type.** Every later cell in a column must have that type.
  You can use type casts like `null::string` to determine the type.
- Integer literals produce an `INT64` column; use a cast like `1::int32` for other numeric types.

### `transitiveClosure(input, from, to [, includeVertices:=bool] [, startingFrom:={...}])`

Computes the transitive closure of a directed relation. The `input` is any relation-producing
expression whose rows describe edges: each row contributes an edge from the value in its `from`
column to the value in its `to` column (`from` and `to` name string columns of the input, and
rows with a null vertex are ignored). The result is a two-column relation with columns named
`from` and `to`, holding one row for every ordered pair `(a, b)` where `b` is reachable from
`a` by following one or more edges.

With `includeVertices:=true` (default `false`), the reflexive pair `(v, v)` is additionally
emitted for every vertex `v` that appears in the relation, yielding the *reflexive*-transitive
closure.

A typical input is a **lineage relation table**. For a column with a lineage definition,
preprocessing materializes a companion table (named after
that column) with one row per direct edge, holding the child lineage in a `lineage` column and
its direct parent in a `parent` column (null for roots). Its closure pairs every lineage with
each of its descendants:

```
pango_lineage.transitiveClosure(parent, lineage).order(by:={from, to})
```

**Counting a lineage together with all of its sublineages.** Joining the reflexive closure's
`to` column against a data table's lineage column and grouping by `from` sums, for each lineage,
all sequences below it in the hierarchy (and — thanks to the reflexive pair — the lineage's own
sequences):

```
pango_lineage.transitiveClosure(parent, lineage, includeVertices:=true)
  .join(data, to = lineage_column)
  .group(by:={from}, aggs:={count := count()})
  .order(by:={from})
```

Here `lineage_column` is a `STRING` column of `data` holding each sequence's lineage. Because
`join` requires both key columns to have the same type and the closure emits `STRING` columns,
the joined-against column must itself be `STRING` (a lineage column configured with an index is
dictionary-encoded and cannot be used as the join key directly).

**Starting from selected vertices.** `startingFrom` restricts the closure to the given source
vertices: only pairs whose `from` is one of them are emitted, and only the part of the graph those
vertices reach is ever walked. Asking for the descendants of one lineage therefore costs one search
instead of one per vertex in the relation:

```
pango_lineage.transitiveClosure(parent, lineage, includeVertices:=true, startingFrom:={'B.1.1.7'})
  .join(data, to = lineage_column)
  .group(by:={from}, aggs:={count := count()})
```

A vertex named in `startingFrom` that does not occur in the relation contributes no rows, not even
its reflexive pair.

**Restrictions:**

- `from` and `to` must be `STRING` columns of the input, written as identifiers (e.g. `parent`).
- `startingFrom` must be a set literal, e.g. `{'A', 'B'}`, whose elements are constant scalar
  expressions of type string: they may not refer to columns.

**Output:** the reachable `{from, to}` pairs. The order of rows is not guaranteed; use
`order(...)` for a deterministic order.

---

## Writing to tables

### `insertInto(query: expression, table: symbol)`

Runs `query` and inserts the resulting rows into `table` — a query
against table A whose result lands in table B, expressed as a single RhyQL query. It is a write statement: it mutates the target table
rather than returning rows to the caller.

```
source.filter(country='CH').insertInto(archive)
source.filter(country='CH').project({primaryKey, country, age}).insertInto(archive)
```

The target is written as an identifier (`archive`). It must be an existing table in the database;
`insertInto` never creates a table (use
[`createTable`](#createtabletable-symbol-columns-record-primarykey-symbol) for that).

**Column matching.** The query's output columns are matched to the target table's columns *by name*.
Every column of the target table must be produced by the query; any extra output columns are ignored.
Use `project({...})` (or `map({...})`) to shape the result so it lines up with the target's schema.
A missing column, or a value whose type does not match the target column, is a query error and no
rows are inserted.

**Placement.** `insertInto` is a *write statement*, not a pipeline operator: it must be the whole
query (its outermost operation) and cannot be chained further (e.g. `x.insertInto(y).filter(...)` is
not valid).

**Limitation:** only value columns (`STRING`, `INT32`, `INT64`, `FLOAT`, `DATE32`, `BOOL`, `BINARY`) round-trip
through an insert query. A sequence column is decompressed to a plain string when read into a
pipeline, which does not match the structured form the target's sequence column expects, so query
results containing sequence columns cannot be inserted.

It bumps the data version of the database it is applied to. The statement itself mutates its target
table in place, so it is not safe to run next to other queries against the same database; the
[`POST /admin/query`](api.md#post-adminquery) endpoint - the only way to issue it over the API -
therefore applies it to a database loaded from the data directory and saves the result back as a new
data version, which is served once the directory watcher picks it up.

### `update(table: symbol, set: record, where?: expression)`

Assigns new values to columns of the rows of a table, like SQL's
`UPDATE <table> SET <column> = <value>, ... WHERE <predicate>`. Like `insertInto`, it is a write
statement: it must be the whole query and returns a summary instead of rows:

```json
{"updatedRows": 2}
```

```
update(data, set := {age := 42}, where := primaryKey = 'key1')
update(data, set := {division := 'Zurich', age := null}, where := division = 'Bern' && age < 10)
update(data, set := {test_boolean_column := false})
update(data, set := {division := country, country := division})
update(data, set := {qc_value := age, region := at(country, 1)}, where := age < 10)
data.update({age := 42}, where := primaryKey = 'key1')
```

**Rows.** `where` is a filter predicate over the columns of `table`, as in `filter(...)`; only the
matching rows are updated. As in SQL, without `where` every row of the table is updated. `where` can
only be passed by name. The rows are selected before any value is assigned, so the predicate sees the
values from before the update even if it reads an updated column.

**Values.** `set` is a record mapping each column to update to its new value, which is computed for
every selected row. A value is anything a [`map`](#mapexpressions) assignment
can compute: a literal, a column of the row, or a scalar function such as `at`. Columns are read as
in queries, so sequence and compressed string columns are read as strings. `null` clears the rows. Each column can be assigned at most once.

All values are computed from the table as it was before the update, and before anything is written,
so `{division := country, country := division}` swaps two columns, and a value that cannot be
assigned rejects the whole statement without changing the table.

The value must have the column's type, except that integers can be assigned to `INT32`, `INT64` and
`FLOAT` columns (an integer that does not fit an `INT32` column is an error), and that any string
value can be assigned to any string column:

| Column type                         | Value examples                                   |
|-------------------------------------|--------------------------------------------------|
| `INT32`, `INT64`                    | `3`, `-1`, `age`                                 |
| `FLOAT`                             | `3.14`, `0`, `qc_value`, `age`                   |
| `BOOL`                              | `true`, `false`, `test_boolean_column`           |
| `DATE32`                            | `'2021-03-15'::date`, `date`                     |
| `STRING` (plain, indexed or zstd compressed) | `'Basel'`, `country`, `at(main, 100)`  |
| `BINARY`                            | `'ACGT'::binary`, `payload`                      |
| any of them                         | `null`                                           |

**Limitation:** sequence columns and string columns backed by a phylogenetic tree cannot be updated.

It bumps the data version and, like `insertInto`, mutates the table in place, so it is not safe to
run next to other queries against the same database; over the API it is issued through
[`POST /admin/query`](api.md#post-adminquery).

### `delete(table: symbol, where?: expression)`

Removes the rows of a table, like SQL's `DELETE FROM <table> WHERE <predicate>`. Like `insertInto`,
it is a write statement: it must be the whole query and returns a summary instead of rows:

```json
{"deletedRows": 2}
```

```
delete(data, where := primaryKey = 'key1')
delete(data, where := division = 'Bern' && age < 10)
delete(data, where := main.at(2) = 'A')
delete(data)
data.delete(where := age.isNull())
```

**Rows.** `where` is a filter predicate over the columns of `table`, as in `filter(...)`; only the
matching rows are deleted. As in SQL, without `where` every row of the table is deleted. `where` can
only be passed by name. The rows are selected before any is removed, so a predicate that cannot be
evaluated rejects the statement without changing the table.

The rows are removed from every column of the table and from its indexes, including sequence columns
and string columns backed by a phylogenetic tree; a deleted primary key can be inserted again. The
remaining rows are moved together in place, and only the parts of the table holding deleted rows
are touched. Some memory of the deleted rows is not reclaimed: values of indexed string columns and
insertions that no longer occur stay in their dictionaries, and the characters beyond the first 12
of deleted plain strings stay in their chunk.

It bumps the data version and, like `insertInto`, mutates the table in place, so it is not safe to
run next to other queries against the same database; over the API it is issued through
[`POST /admin/query`](api.md#post-adminquery).

### `createTable(table: symbol, columns: record, primaryKey?: symbol)`

Creates a new, empty table with the given schema. Like `insertInto`, it is a write statement: it must
be the whole query and returns a summary instead of rows:

```json
{"createdTable": "covid"}
```

```
createTable(covid, {
   primaryKey := string,
   country := string(generateIndex := true),
   age := int32,
   date := date,
   main := nucleotideSequence(reference := main),
   "S" := aminoAcidSequence(reference := "S"),
   unaligned_main := zstdCompressedString(
      dictionary := reference_genomes.filter(name = 'main').project({sequence})
   )
}, primaryKey := primaryKey)
```

The table name is an identifier made of letters, digits, `_` and `-`, other than `database_schema` and `data_version`.
It must not name an existing table (built-in tables such as `reference_genomes` included).

`columns` is a record mapping each column name to its type. A type is written either as a bare name
(`int32`) or with named options (`string(generateIndex := true)`). Column names that are not plain
identifiers can be written as quoted identifiers, e.g. `"S:ORF1a" := aminoAcidSequence(reference := "S:ORF1a")`. The types mirror those of
`database_config.yaml`:

| Type                          | Options                           | Column                                                        |
|-------------------------------|-----------------------------------|---------------------------------------------------------------|
| `string`                      | `generateIndex := <bool>`         | string; with `generateIndex := true` dictionary encoded and indexed |
| `int32` / `int`, `int64`      |                                   | 32 / 64 bit integer                                           |
| `float`                       |                                   | floating point number                                         |
| `boolean`                     |                                   | boolean                                                       |
| `binary`                      |                                   | arbitrary bytes, given and output base64 encoded in NDJSON    |
| `date`                        | `generateIndex := <bool>`         | date; with `generateIndex := true` dictionary encoded and indexed |
| `nucleotideSequence`          | `reference := <name>` (required)  | aligned nucleotide sequence                                   |
| `aminoAcidSequence`           | `reference := <name>` (required)  | aligned amino acid sequence                                   |
| `zstdCompressedString`        | `dictionary := <query>` (required) | string, zstd compressed with a dictionary (e.g. unaligned sequences) |

**References.** Sequence columns require the `reference := <name>` option, which names the row of
the built-in `reference_genomes` table to take their reference sequence from: the row with that
`name` whose `type` matches the column (`nucleotide` for `nucleotideSequence`, `amino_acid` for
`aminoAcidSequence`), e.g. `segment := nucleotideSequence(reference := main)`. The reference is never
derived from the column name.

**Dictionaries.** A `zstdCompressedString` column requires the `dictionary := <query>` option, a
query that must produce exactly one row with exactly one `string` column; its value is the
column's compression dictionary. For unaligned sequences this is usually the reference, e.g.
`reference_genomes.filter(name = 'main' && type = 'nucleotide').project({sequence})`.

References and dictionaries are copied into the table's schema when it is created, so later
changes to the tables they come from do not affect existing tables. Creating a sequence column
fails if there is no matching reference.

**Primary key.** The optional `primaryKey` names one of the columns, which must be a `string`
column without `generateIndex`.

**Limitation:** lineage indexes (`generateLineageIndex`) and phylogenetic tree fields
(`isPhyloTreeField`) need their definition files and cannot be declared with `createTable`.

Fill the new table with [`insertInto`](#insertintoquery-expression-table-symbol), or append to it
through the regular append path. The statement bumps the data version and, like `insertInto`, is only
available through [`POST /admin/query`](api.md#post-adminquery) over the API, or through `query()` of
the [Python bindings](python_bindings.md).

### Views

A view is a query stored in the database under a name, which every query can use like a table:

```
createView(recentGermany, data.filter(date >= '2021-01-01'::date && country = 'Germany'))

recentGermany.group(by := {pango_lineage}, aggs := {n := count()})
```

A view is **expanded, not executed**: where a query names a view in place of a table, the view's
query is used in its place, as for a [definition](#function-definitions) without parameters, so
filters and projections of the query apply to the underlying tables just as if the view's query
was written out. Views are used through the read endpoint like tables and are available to every
user who can query the database; creating and dropping them are write statements.

A view only stands in for a table name where a query is expected: as the query itself, the input
of a pipeline function (e.g. `filter` or `group`), either side of `join` and `unionall`, the
subquery of `in`, the input of `insertInto`, or the argument of a `table` parameter of a
definition. A column or function with the same name is not affected, a table of the same name
takes precedence over the view, and a query's own `let` definition of the same name takes
precedence over both. Two arguments take a table name rather than a query and reject a view: the
`lineages` and `aliases` tables of `lineageFromTables`, and the `dictionary` of
`zstdCompressedString` in `createTable` (write `v.project({...})` instead of `v`). The query of a
view sees the standard library and the tables and views of the database, but not the definitions of
the query that uses it. A view may use other views, but not itself, directly or through other
views. Views count toward the [limits of the expansion](#function-definitions) of the query that
uses them, like calls of definitions: the whole query, with its views and the calls of the standard
library and of definitions in them expanded, may be nested at most 200 levels deep and nest at
most 100 views and calls of definitions in each other.

The views are kept in the built-in table `view_definitions` (columns `name` and `query`), which can
be queried like any other table: `view_definitions.project({name, query})` lists the views and their
queries. `tables()` lists only tables, not views. The table can only be changed with `createView`
and `dropView`: `insertInto`, `update` and `delete` reject it, and so does appending data to it
(e.g. with `append_data_from_string` of the [Python bindings](python_bindings.md)).

#### `createView(view: symbol, query: expression, replace?: bool)`

Stores `query` as the view `view`. It is a write statement: it must be the whole query and returns a
summary instead of rows:

```json
{"createdView": "recentGermany"}
```

The view name follows the rules of table names (letters, digits, `_` and `-`) and must not name a
table. It must not name another view either, unless `replace := true` is given, which replaces that
view (or creates it if there is none). `replace` can only be given by name. Replacing a view may break the views that use it, which then fail when they are used. The
query is validated when the view is created: the statement fails, leaving the database
unchanged, if the query does not convert against the current tables and views, or if it would make
a view refer to itself (e.g. `createView(a, a.filter(...), replace := true)`). The query is
validated as it is stored (see below): the stored text is parsed back.

The query is stored in normalized RhyQL, as the query engine prints it: e.g.
`createView(swiss, data.filter(country='CH'))` stores `data.filter(country = 'CH')`, with the
spacing, the quoting of names and the parentheses of the query normalized. A `createView` statement
may not start with `let` definitions: a view's query can only use the standard library, tables and
other views. Calls of the [standard library](#standard-library) are stored as calls and resolved
when the view is used, so the view follows later changes of the library. A view's query is parsed
when a request uses the view, once per request, not at every use in the request. As the stored
query is RhyQL, a change of the language may break it: the database then still loads, logs a
warning naming each view whose query does not parse any more, and only the queries that use the
view fail. An error in a view, also one in the expansion of its query, names
the view and where it is used, and also the views and definitions it is nested in, outermost first,
e.g. `in view 'recentGermany' at 1:1: Parse error at ...` or
`in view 'a' at 1:1: in view 'b' at 1:1: groupBy() requires argument 'aggs'`.

#### `dropView(view: symbol)`

Removes the view `view`, returning `{"droppedView": "<view>"}`. It fails if there is no view of that
name, also if `view` names a table. Views that use the dropped view are kept, but break: the queries
that use them fail until it is created again.

Like the other write statements, `createView` and `dropView` bump the data version and are only
available through [`POST /admin/query`](api.md#post-adminquery) over the API, or through `query()` of
the [Python bindings](python_bindings.md).

---

## Scalar Functions

Scalar functions are evaluated once per row of their input and can be used wherever a scalar expression is expected.

### `at(input, position)`

Extracts the single character of a string or sequence `input` at the 1-based `position`, returning it as a string. `position` must be greater than 0. If `position` is past the end of the value, the result is an empty string `""` (a `null` value yields `null`).

The square-bracket notation `input[position]` is shorthand for `input.at(position)`.

```
data.map({second_char := primary_key.at(2)})
data.map({second_char := primary_key[2]})
data.filter(main[100] = 'A')
```

### `isoWeek(input)`

Maps a date `input` to its ISO 8601 week date, formatted as `<ISO-year>-W<ISO-week>` (e.g. `2026-W12`), as a string. The ISO week-numbering year is used, so it can differ from the calendar year around January (e.g. `2021-01-01` is `2020-W53`); the zero-padded week keeps the value chronologically sortable within a year. `input` must be a date. A `null` date yields `null`.

```
data.map({week := date.isoWeek()})
```

### `extractYear(input)`

Maps a date `input` to its calendar year as an `int32` (e.g. `2021-03-21` is `2021`). Unlike the year in `isoWeek`, this is never the ISO week-numbering year: `2021-01-01` is `2021`. `input` must be a date. A `null` date yields `null`.

```
data.map({year := date.extractYear()})
data.group(by:={date.extractYear()}, aggs:={count:=count()})
```

### `concat(left, right)`

Concatenates the two string arguments `left` and `right` into a single string.
Both arguments must be strings (any scalar string expression).
If either side is `null`, the result is `null`.
To concatenate more than two strings, nest the calls: `concat(concat(a, b), c)`.

```
data.map({full_name := concat(concat(first_name, ' '), last_name)})
data.map({greeting := 'Hi '.concat(first_name)})
```

### `hash(input)`

Hashes the integer `input` to a pseudo-random 64-bit integer, e.g. to order rows deterministically but
without a visible pattern. `input` must be an `int32` or `int64`; a number gives the same hash in both
types. The result is an `int64` and can be negative. A `null` value yields `null`.

The hash is deterministic, but its values may change between RhyDB versions: do not store them or rely
on specific values.

```
data.map({h := age.hash()})
data.withOrdinality(as:=row).map({h := row.hash()}).order(by:={h})
```

### `bitwiseXor(left, right)`

The bitwise "exclusive or" of the integers `left` and `right`: each bit of the result is set if exactly one
of the two bits is set. Both arguments must be an `int32` or an `int64`. The result is an `int32` if both
arguments are `int32`, and an `int64` otherwise. If either argument is `null`, the result is `null`.

```
data.map({x := age.bitwiseXor(1)})
data.withOrdinality(as:=row).map({h := hash(bitwiseXor(row, 42))})
```

### `coalesce(left, right)`

Returns the first non-`null` value.

| `left` | `right` | `left.coalesce(right)` |
|--------|---------|------------------------|
| `'a'`  | `'b'`   | `'a'`                  |
| `'a'`  | null    | `'a'`                  |
| null   | `'b'`   | `'b'`                  |
| null   | null    | null                   |

Rules:
- Both arguments must have the same type.
- An integer literal takes the type of the other argument if that is an `int32` or a `float`, so
  `age.coalesce(0)` is an `int32` for an `int32` column.
- A bare `null` takes the type of the other argument.
- To take the first non-null value of more than two arguments, nest the calls:
  `coalesce(a, coalesce(b, c))`.

```
data.map({country := country.coalesce('unknown')})
data.map({age := age.coalesce(0)}).filter(age > 3)
```

### `currentTime()`

The time the query started, as a `timestamp` in UTC with microsecond resolution. Every call in a query,
including calls in subqueries, returns the same value. `currentTime()` takes no arguments, so it cannot
be called with the method call syntax.

```
data.map({queried_at := currentTime()})
table({{now := currentTime(), micros := currentTime()::int64}})
```

### `between(column, from, to)`

True if `column` is between `from` and `to` (both bounds inclusive). Use `null` for an open bound. Works for dates, integers, and floats. It does not work for timestamps; use comparison operators instead.

```
date.between('2021-01-01'::date, '2021-12-31'::date)
age.between(18, 65)
qc_value.between(0.9, null)
```

Alternatively, use comparison operators:
```
date >= '2021-01-01'::date && date <= '2021-12-31'::date
```

### `in(column, {values})` / `in(column, subquery)`

True if the column value is one of the given values. Works for string, integer, float, date, timestamp, and boolean columns; every value must be a literal of the column's type. An empty set `{}` matches no rows.

```
country.in({'Germany', 'France', 'Italy'})
year.in({2020, 2021})
qc_value.in({0.5, 1.0})
date.in({'2021-01-01'::date, '2021-06-01'::date})
```

Instead of a set literal, the values may be given by a subquery: any table expression with exactly one column of the column's type. The subquery is uncorrelated — it cannot refer to the row being filtered — and is executed once while the query is planned; its non-null values then act like a set literal. A subquery is only supported where the predicate belongs to a `filter` or `map`.

```
data.filter(country.in(data.filter(region = 'Asia').project({country})))
```

### `is(left, right)`

Null-safe equality (SQL `IS NOT DISTINCT FROM`): like `left = right`, but it is never null. Two
nulls are equal, and a null is not equal to any other value.

| `left` | `right` | `left = right` | `left.is(right)` |
|--------|---------|----------------|------------------|
| `'a'`  | `'a'`   | true           | true             |
| `'a'`  | `'b'`   | false          | false            |
| `'a'`  | null    | null           | false            |
| null   | null    | null           | true             |

So `!(country.is('Germany'))` also returns the rows where `country` is null, and
`country.is(null)` is the same as `country.isNull()`. A bare `null` operand takes the type of the
other side.

In a `filter` directly on a table, one side must be a column and the other a literal value, as for
`=`. In `map` and in filters on computed columns, both sides can be any expression.

```
country.is('Germany')
!(country.is('Germany'))
data.map({sameCountry := country.is(origin_country)})
```

### `isNull(column)`

True if the column value is NULL.

```
isNull(date)
```

### `isNotNull(column)`

True if the column value is not NULL.

```
isNotNull(pango_lineage)
```

### `like(column, pattern)`

True if the column value matches the regular expression `pattern`. Uses [RE2 syntax](https://github.com/google/re2/wiki/Syntax).

```
division.like('Basel.*')
primary_key.like('key_[0-9]+')
```

### `lineage(column, value [, includeSublineages:=bool] [, recombinantFollowingMode:=string])`

True if the lineage column matches `value`: its canonical lineage or any of its aliases. The
column must have `generateLineageIndex` set in the schema.

`includeSublineages` (default `false`) also matches all lineages below `value`, together with their
aliases. A `value` that is no lineage or alias of the definition matches nothing. `value` cannot be
`null`; use `isNull(column)` instead.

`recombinantFollowingMode` controls handling of recombinant lineages when `includeSublineages` is `true`:
- `"doNotFollow"` (default) — only non-recombinant parent-child relationships
- `"alwaysFollow"` — include recombinants with at least one parent in the searched clade
- `"followIfFullyContainedInClade"` — include recombinants only if all parents are in the clade

```
pango_lineage.lineage('B.1.1.7')
pango_lineage.lineage('B.1.1.7', includeSublineages:=true)
pango_lineage.lineage('XBB', includeSublineages:=true, recombinantFollowingMode:='alwaysFollow')
```

### `lineageFromTables(column, value, lineages, aliases [, includeSublineages] [, recombinantFollowingMode])`

The same as `lineage(...)`, but reads the lineage hierarchy from the explicitly given lineage
relation table `lineages` and alias table `aliases`. `lineage(column, value, ...)` is
`lineageFromTables(column, value, column, column_aliases, ...)`, over the tables that preprocessing
materializes for every column with a lineage definition (see
[lineage_definitions.md](lineage_definitions.md)):

```
pango_lineage.lineageFromTables('B.1.1.7', pango_lineage, pango_lineage_aliases)
pango_lineage.lineageFromTables('XBB', pango_lineage, pango_lineage_aliases,
   includeSublineages:=true, recombinantFollowingMode:='alwaysFollow')
```

Both are rewritten into `in(...)`, `unionall(...)` and `transitiveClosure(...)` over the tables,
which compute the result when the query runs.

`lineages` and `aliases` must be table names. These tables will be automatically generated by `rhydb preprocessing`
for every lineage in the input data. But they can also be manually maintained. `lineages` stores the hierarchical lineage
relation and requires the columns `lineage` and `parent`. `aliases` stores the alias relation and requires the columns
`lineage` and `alias`.

### `cladeOf(edges, lineageName)` and lineage edges

[Standard library](#standard-library) helpers for filtering by a lineage and its sublineages.

The edge helpers turn a lineage table and its alias table (see `lineageFromTables`) into the graph
of the lineage system, as a table with the columns `edge_from` and `edge_to`: an edge from each
parent to its child, from each lineage to itself, and in both directions between a lineage and
each alias. `lineages` needs the columns `lineage`, `parent` and `is_recombinant_edge` (and
`recombinant_clade_ancestor` for `lineageEdgesWithContainedRecombinants`), `aliases` the columns
`lineage` and `alias`. The helpers differ in the edges to recombinants, one per recombinant mode:

| Edges                                                      | Same as `recombinantFollowingMode` |
|------------------------------------------------------------|------------------------------------|
| `lineageEdges(lineages, aliases)`                          | `'doNotFollow'`                    |
| `lineageEdgesWithRecombinants(lineages, aliases)`          | `'alwaysFollow'`                   |
| `lineageEdgesWithContainedRecombinants(lineages, aliases)` | `'followIfFullyContainedInClade'`  |

`cladeOf(edges, lineageName)` is every lineage reachable from `lineageName` along `edges` (the
lineage, its sublineages and their aliases), as a one-column table for `column.in(...)`:

```
let pango := lineageEdges(pango_lineage, pango_lineage_aliases),
data.filter(pango_lineage.in(pango.cladeOf('B.1.1.7')))
```

### `phyloDescendantOf(column, node)`

True if the phylogenetic tree column value is a descendant of `node`.

```
usherTree.phyloDescendantOf('NODE_0000072')
```

### `nucleotideEquals(position:=n, symbol:=s, sequenceName:=name)`

True if the nucleotide sequence has symbol `s` at 1-based position `n`. Use `.` as a wildcard symbol (matches the reference).

```
nucleotideEquals(position:=100, symbol:='A', sequenceName:='main')
```

### `aminoAcidEquals(position:=n, symbol:=s, sequenceName:=name)`

Same as `nucleotideEquals` but for amino acid sequences.

```
aminoAcidEquals(position:=501, symbol:='Y', sequenceName:='S')
```

### `hasMutation(position:=n, sequenceName:=name)`

True if the nucleotide sequence has a symbol at position `n` that differs from the reference and is not `N`.

```
hasMutation(position:=100, sequenceName:='main')
```

### `hasAAMutation(position:=n, sequenceName:=name)`

Same as `hasMutation` but for amino acid sequences.

```
hasAAMutation(position:=501, sequenceName:='S')
```

### `insertionContains(position:=n, value:=regex, sequenceName:=name)`

True if the nucleotide sequence has an insertion after 1-based position `n` that matches regex `value`. Position 0 means before the first symbol. The regex may contain valid nucleotide symbols and `.*`.

```
insertionContains(position:=100, value:='A.*G', sequenceName:='main')
```

### `aminoAcidInsertionContains(position:=n, value:=regex, sequenceName:=name)`

Same as `insertionContains` for amino acid sequences. The stop-codon symbol `*` must be escaped as `\\*` in the regex.

```
aminoAcidInsertionContains(position:=214, value:='.*EPE', sequenceName:='S')
```

### `maybe(child)`

Relaxes the child expression: true if the child is possibly true (allowing ambiguous symbols). See [maybe_documentation.md](maybe_documentation.md).

```
maybe(nucleotideEquals(position:=122, symbol:='A', sequenceName:='main'))
```

### `exact(child)`

Tightens the child expression: requires an exact (non-ambiguous) match. See [maybe_documentation.md](maybe_documentation.md).

```
exact(nucleotideEquals(position:=300, symbol:='G', sequenceName:='main'))
```

### `nOf(count, {children} [, matchExactly:=bool])`

True if at least `count` of the child expressions are true. If `matchExactly` is `true`, returns true if exactly `count` child expressions are true.

An `nOf` with `matchExactly:=true` is evaluated as two filters over its children, so nesting it doubles the filter with every level. A query is rejected when the children of one such `nOf` expand to more than 10000 filter nodes, which happens at a nesting depth of about 12.

```
nOf(2, {
  nucleotideEquals(position:=241, symbol:='T', sequenceName:='main'),
  nucleotideEquals(position:=3037, symbol:='T', sequenceName:='main'),
  nucleotideEquals(position:=23403, symbol:='G', sequenceName:='main')
})
```

### `nucleotideMutationProfile(distance:=n, ..., sequenceName:=name)`

True if a sequence has at most `distance` **conservative differences** from a profile sequence.

A position counts as a difference when the database sequence's symbol is **not** ambiguity-compatible with the profile symbol at that position (e.g. `R` is compatible with `A` because `R` represents A or G; `N` is compatible with any definitive base). Positions where the profile symbol is `N` (missing) are skipped and never counted as differences.

**Profile input — exactly one of the following named arguments:**

- `querySequence:='<seq>'` — a full sequence string of the same length as the reference. Each character must be a valid nucleotide symbol.
- `sequenceId:='<id>'` — the primary key of a sequence already in the database, used as the profile.
- `mutations:={{position:=n, symbol:='X'}, ...}` — a set of mutations relative to the reference. Positions are 1-based. Positions not listed retain the reference symbol. An empty set `{}` means the profile equals the reference.

```
-- Within 5 mutations of the reference (empty mutation list = reference)
nucleotideMutationProfile(distance:=5, mutations:={})

-- Within 2 mutations of a specific stored sequence
nucleotideMutationProfile(distance:=2, sequenceId:='key_123')

-- Within 3 mutations of a profile defined by two substitutions
nucleotideMutationProfile(distance:=3, mutations:={
  {position:=241, symbol:='T'},
  {position:=23403, symbol:='G'}
})

-- Same but targeting a named sequence in a multi-segment database
nucleotideMutationProfile(distance:=3, sequenceName:='S', mutations:={
  {position:=501, symbol:='Y'}
})
```

### `aminoAcidMutationProfile(distance:=n, ..., sequenceName:=name)`

Same as `nucleotideMutationProfile` but for amino acid sequences. `symbol` values must be valid amino acid characters.

```
aminoAcidMutationProfile(distance:=2, sequenceName:='S', mutations:={
  {position:=501, symbol:='Y'},
  {position:=452, symbol:='R'}
})
```

---

## Complete Examples

### Count sequences by country, ordered by count

```
data
  .group(by:={country}, aggs:={count:=count()})
  .order(by:={count.desc()})
```

### Sequences with a specific mutation, showing details

```
data
  .filter(hasMutation(position:=23403))
  .project({primary_key, country, date, pango_lineage})
  .order(by:={date})
  .limit(100)
```

### Mutations above 5% prevalence in a lineage

```
data
  .filter(pango_lineage.lineage('B.1.1.7', includeSublineages:=true))
  .mutations(minProportion:=0.05, sequenceNames:={main})
```

### Date range filter with null exclusion

```
data
  .filter(date.between('2021-01-01'::date, '2021-06-30'::date))
  .group(by:={pango_lineage}, aggs:={count:=count()})
  .order(by:={pango_lineage})
```

### Complex filter combining multiple conditions

```
data
  .filter(
    country = 'Germany'
    && age > 18
    && pango_lineage.lineage('B.1.1.7', includeSublineages:=true)
    && nOf(2, {
         nucleotideEquals(position:=241, symbol:='T'),
         nucleotideEquals(position:=3037, symbol:='T'),
         nucleotideEquals(position:=23403, symbol:='G')
       })
  )
  .group(by:={}, aggs:={count:=count()})
```

### Paginated results

```
data
  .order(by:={primary_key})
  .offset(50)
  .limit(25)
  .project({primary_key, country, date})
```

### Amino acid insertions with a filter

```
data
  .filter(aminoAcidInsertionContains(position:=214, value:='.*PE', sequenceName:='S'))
  .aminoAcidInsertions()
  .order(by:={insertedSymbols, position})
```

### Combine two filtered groups with unionall

```
unionall(
  data.filter(division='Aargau').project({division}),
  data.filter(division='Bern').project({division})
).group(by:={division}, aggs:={count:=count()})
 .order(by:={asc(division)})
```
