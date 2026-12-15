# Sequence Storage

This document explains how sequences are stored in RhyDB.

## Overview

A sequence column (`storage::column::SequenceColumn<SymbolType>`, with `SymbolType` `Nucleotide` or
`AminoAcid`) stores its rows in **sequence chunks**: one immutable `SequenceChunk` per ingestion
chunk of up to 2^16 rows (see `RowId`: the global row id of row `r` of chunk `k` is `k << 16 | r`).
The chunks, their indexes and the algorithms on them live in `storage/sequence/` (namespace
`storage::sequence`).
Every chunk stores its rows as differences from its own **local reference** (see
[Local References](#local-references)):

- **Columnar storage** for mutations: per position, the rows whose symbol differs from the local
  reference, one roaring container per symbol (the vertical sequence index).
- **Row-wise storage** for coverage: per row, the covered range and the missing (N symbols in
  nucleotides, X in amino acids) positions within it (the horizontal coverage index).

These structures avoid storing entire bitmaps for all positions, most of which would be empty,
while keeping roaring containers for all variation so that set operations stay fast.

The insertions are not part of the chunks; the column holds them in a column-wide `InsertionIndex`
(one part per chunk).

## Roaring Bitmap Containers

A roaring bitmap container represents a bitmap with a domain of `[0, 2^16)`. The roaring library's
`roaring::Roaring` is an array of such containers, each stored with the high 16 bits of its values,
which lets it represent the full 32-bit domain. A sequence chunk addresses its rows by their
16-bit index in the chunk, so a single container holds any set of the chunk's rows.

`roaring_util::RoaringContainerView` is a non-owning view of a container: it stores the container's
type (`roaring_util::ContainerType`), cardinality, run count and a pointer to its payload, and
rebuilds roaring's container header on the stack whenever it calls into roaring. It can therefore
view a container held by a `RoaringContainer` or a `roaring::Roaring` as well as a bare payload in a
flat buffer (`RoaringContainerView::fromPayload`), which is how the chunk indexes are read in place.
Code outside `roaring_util` never touches roaring's raw containers.

## Sequence Chunks

```
SequenceChunk (immutable value; copying it copies reference counts)
├── shared_ptr<const SequenceReference>   the chunk's local reference text and symbols, shared by
│                                         the chunks of a column with an equal local reference
├── shared_ptr<const Buffer>              the vertical index blob (VerticalSequenceIndex)
└── shared_ptr<const Buffer>              the horizontal coverage index blob
                                          (HorizontalCoverageIndex, including the null rows)
```

The text of a non-null row is the reference, with every symbol the vertical index stores for the
row written over it, and with the missing symbol written over every position the row does not
cover. A null row is stored with an empty covered range and is listed in the null rows of the
coverage index.

Invariants:

- A finished chunk is never modified. `SequenceChunkBuilder` creates chunks row by row (from a
  coverage and a list of `(position, symbol)` mutations, from coverage ranges, or by diffing a
  text against the reference with `addText`); changed chunks are new chunk objects that share the
  unchanged buffers (`withMutations`, `rebasedOnto`, `compacted`).
- The vertical index never stores a row under the reference symbol of its position (not even where
  that is the missing symbol), and only stores non-empty containers. A stored symbol may be the
  missing symbol (when the chunk's local reference differs from the column's reference at a position
  where the latter has the missing symbol).
- Positions and covered ranges lie within the reference; the null rows are rows of the chunk with an
  empty covered range (checked by `validate`, see below).
- `SequenceReference`, `SequenceChunk`, `SequenceChunkBuilder` and the algorithms are templated on
  `SymbolType` and take and return `SymbolType::Symbol`. The vertical index stores a symbol as its
  id, the `uint8_t` value of the symbol (`symbolId` / `symbolOfId` convert).

Since a chunk is a value that only holds reference-counted, immutable buffers, the stored chunks of
a column can be handed to their readers without copying anything, and the algorithms below only need
the chunk, not the column it belongs to.

### Buffers and Ownership

Each index is stored as one pointer-free blob in a `common::Buffer`: an immutable run of bytes whose
first byte is 64-byte aligned. A `Buffer` owns its bytes and is move-only; moving it does not move
the bytes. It is created by a `BufferBuilder` (which allocates the aligned, zeroed bytes, lets them
be written with the bounds-checked `write` and hands them over with `finish()`), or read back from an
archive, which writes a buffer as its size followed by its raw bytes. `Buffer::view<T>(offset,
count)` views values of a trivially copyable type in place and panics if they lie outside the
buffer or `offset` is misaligned for `T`; the indexes read their sections only through it. Where the
bytes live is an implementation detail of `Buffer`, so a memory-mapped buffer can be added later
without changing the indexes.

Ownership is explicit at the chunk: it holds each blob as a `std::shared_ptr<const Buffer>`
(`mutationsBuffer()`, `coverageBuffer()`) and nothing else that points into it.
`VerticalSequenceIndex` and `HorizontalCoverageIndex` are non-owning views of a buffer, like
`RoaringContainerView` of a container: the parsed header and spans into the blob. `mutations()` and
`coverage()` create them on demand with `viewTrusted(buffer)`, which only reads the header (O(1));
a view (and anything viewed through it) is valid as long as the buffer lives. Keeping no views in
the chunk prepares it for a buffer manager that evicts a blob and reloads it elsewhere.

Viewing is separate from validation. `fromBuffer(buffer)` checks a blob in O(size of the blob),
down to the content of every container payload (`RoaringContainerView::fromUntrustedPayload`), which
roaring trusts, and `SequenceChunk::validate()` checks that the parts of a chunk fit together
(stored positions and symbols for rows of the chunk, within the reference, symbols of `SymbolType`
and not the reference symbol). Blobs that
come from outside are validated once, when `SequenceChunk::load` reads them. Blobs built in this
process (by the index builders, `withPositionsReplaced`, rebasing or compaction) are trusted, and
only validated in debug builds, when a builder finishes and when a chunk is constructed. Both
`fromBuffer` and `viewTrusted` are deleted for rvalue buffers, so a view cannot outlive a temporary
buffer. Chunks derived from a chunk share every blob that does not change by copying its
`shared_ptr`.

### Vertical Sequence Index

The vertical index of a chunk is one immutable, position-independent blob:

```
VerticalSequenceIndexHeader                 magic "RVIS", version, num_entries, payload section
VerticalSequenceIndexEntry[num_entries]     24 bytes each, sorted by (position, symbol)
payload section                             64-byte aligned
```

An entry is `(position, cardinality, payload_offset, payload_size, symbol, type)`. The payload
section holds every container's data in roaring's own in-memory representation (the 1024 words of a
bitset container, the sorted `uint16_t` values of an array container, or the runs of a run container),
each bitset 64-byte aligned and every other payload 8-byte aligned, in native byte order.
`VerticalSequenceIndex::container(entry)` views a container in place; `entriesAtPosition(position)`
finds a position's entries by binary search. `VerticalSequenceIndex::fromBuffer` validates a blob
(header, sorting, every entry's bounds, container type, payload size and alignment, and the payload
content: a bitset's number of set bits is its cardinality, array values are strictly ascending, runs
are ascending, apart and end within 2^16). `VerticalSequenceIndexBuilder` writes a blob from containers added in
`(position, symbol)` order; `withPositionsReplaced` writes a copy with the containers of some
positions replaced.

### Horizontal Coverage Index

The coverage index of a chunk is one immutable, position-independent blob:

```
HorizontalCoverageIndexHeader     magic "RHCI", version, num_rows, envelope (min/max start/end),
                                  null rows container type, cardinality and payload size
starts                            uint32_t[num_rows]
ends                              uint32_t[num_rows]
rows_with_missing                 uint32_t[num_rows_with_missing]      ascending row indexes
missing_range_offsets             uint32_t[num_rows_with_missing + 1]  into missing_ranges
missing_ranges                    MissingRange[num_missing_ranges]     sorted maximal runs per row
null_rows                         a roaring container payload          the null rows
```

Each section starts at a 64-byte aligned offset. A row covers a position iff the position lies in
the row's `[start, end)` and in none of its missing ranges. `coveredRows(position)` scans the
starts and ends (with an AVX-512 kernel where available) unless the envelope shows that no row
(`noRowCovers`) or every row (`everyRowCovers`) covers the position. The null rows are stored in
whichever container representation is the most compact and viewed in place (`nullRows()`).
`fromBuffer` validates the section lengths, the envelope, the missing ranges and the null rows (a
valid container of rows with an empty covered range).

## Per-Chunk Algorithms

`storage/sequence/sequence_chunk_algorithms.h` holds the algorithms on the rows of one chunk. Each
takes the chunk and, where it works on a selection, the selected rows as a roaring container of
row indexes in the chunk (`RoaringContainerView`), which must be rows of the chunk (asserted):

| Function | Result |
| --- | --- |
| `reconstructSequences(chunk, rows[, texts])` | the texts of the selected rows, as strings or into one contiguous buffer (reference, then stored symbols via subset ranks, then the missing symbol outside the coverage) |
| `symbolsAt(chunk, position, rows, symbols)` | the character at one position of each selected row, without reconstructing the texts |
| `storedSymbolsAt(chunk, position)` | returns `(symbol, rows)` where `rows` is a bitmap of all row ids that have `symbol` at `position` |
| `rowsWithSymbolsAt(chunk, position, symbols, rows)` | the selected non-null rows whose text has one of `symbols` at the position (the reference and the missing symbol included) |
| `coveredRows(chunk, position[, rows])` | the (selected) rows covering a position |
| `addSymbolCounts(chunk, [rows,] counts)` | adds, per position and symbol, the number of (selected) rows covering the position with that symbol (mutation counting) |
| `groupRowsBySymbolAt(chunk, position, rows)` | the selected rows grouped by their symbol at a position, stored symbols as views, a uniform chunk as one symbol, the null rows apart (bitmap aggregation by `seq.at(p)`) |

The selected rows may include null rows, which cover no position (`reconstructSequences` writes
the missing symbol everywhere for them); callers that distinguish them consult
`SequenceChunk::nullRows()`.

The column-level operations call them chunk by chunk, each against the chunk's local reference:
the mutations operator sums `addSymbolCounts` over the chunks of the filter, the `seq.at(p)`
dimension index of the bitmap aggregation calls `groupRowsBySymbolAt`, mutation profiles
reconstruct single rows, and the table scan reconstructs the texts of the scanned rows per chunk.

### Row set plans

Symbol filters (`SymbolInSet`) do not read the indexes themselves. The column describes the
selected rows as a `RowSetPlan` (`row_set_plan.h`, `SequenceColumn::planSymbolsAt`) from the chunks'
metadata alone, and the query engine translates the plan into its filter operators
(`compileRowSetPlan`). A plan is set algebra (union, difference) over leaves that storage evaluates
one chunk at a time, each restricted to a `ChunkGroup`, which holds the chunks it reads. The query
engine collects the views of the cheap leaves for all chunks when compiling and evaluates the
coverage scans lazily, only for the chunks a query evaluates:

| Leaf | Rows | Evaluated by |
|------|------|--------------|
| `ALL_ROWS` | every row | a range |
| `NULL_ROWS` | the rows without a sequence | a view of the null rows |
| `STORED_ROWS_WITH(p, S)` | the rows storing a symbol of `S` at `p` | views from `storedSymbolsAt` |
| `COVERED_ROWS(p)` | the rows covering `p` | `coveredRows` (a scan) |

Only whether the chunk's reference symbol at `p` is in the queried set varies between chunks, so
the chunks are split into at most two groups, each with one of these plans (`¬S` is the complement
of `S`):

| reference in `S` | missing in `S` | plan |
|------------------|----------------|------|
| no | no | `STORED_ROWS_WITH(p, S)` |
| no | yes | `(ALL_ROWS − COVERED_ROWS(p)) ∪ STORED_ROWS_WITH(p, S)` |
| yes | no | `COVERED_ROWS(p) − STORED_ROWS_WITH(p, ¬S)` |
| yes | yes | `ALL_ROWS − STORED_ROWS_WITH(p, ¬S)` |

The plans with `ALL_ROWS` contain the null rows, the others do not; `NULL_ROWS` is subtracted or
added so that the null rows are selected exactly if the filter asks for them.

## Sequence Column

`SequenceColumn<SymbolType>` holds `std::vector<std::shared_ptr<const SequenceChunk<SymbolType>>>`,
one per appended ingestion chunk and indexed by chunk id, the column's reference and the insertion
index.

- **Appending** (`appendChunk`): the table chunk builder diffs every inserted sequence against the
  column's reference (`BufferedSequence`); the column turns the buffered rows into one new
  `SequenceChunk` with its own local reference. The stored chunks are never changed.
- **Deleting rows** (`deleteRows`, see `RowCompaction`): a chunk that loses all rows is dropped, a
  chunk that loses some is rebuilt through the builders without them (`SequenceChunk::compacted`,
  keeping its local reference), and every other chunk is kept as it is (the same object).
- **Serialization**: the distinct local references are written once each, as their differences
  from the column's reference, then per chunk the index of its local reference and the two index
  blobs as their size followed by their raw bytes (as `Buffer`s). Loading reads each blob into a
  new 64-byte aligned `Buffer` and validates the chunk once (`SequenceChunk::validate`); nothing is
  rebuilt.

### Local References

When a chunk is built (`SequenceChunkBuilder::finishWithLocalReference`), its local reference is,
at every position, the symbol most of its covered rows carry (`mostCommonSymbols`); ties prefer
the column's reference symbol, which uncovered positions keep. The chunk is then rebased onto it
(`rebasedOnto`). Choosing the reference per chunk means:

- A chunk depends only on its own rows, so appending never changes the stored chunks.
- The local reference adapts to local variation: when similar sequences are ingested together
  (e.g. ordered by lineage or date), the vertical indexes can get smaller.

A `SequenceReference` is a base text plus the sorted `(position, symbol)` pairs where it differs
from it (`withSymbolsReplaced`), so a local reference shares the column's reference text and only
costs its differences. Chunks with equal local references share one `SequenceReference`. For
example, 173 chunks of SARS-CoV-2 wastewater reads have 112 distinct local references, which take
about 18 KB beside the shared 60 KB reference (6.7 MB as full copies).

## Reading Sequences in Queries

The table scan reconstructs the texts of the scanned rows chunk by chunk: the non-null rows of each
chunk are passed to `reconstructSequences` as one container, and each text is compressed with zstd
against the column's reference sequence (the null rows are output as nulls).
