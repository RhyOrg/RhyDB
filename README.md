# RhyDB

High-performance analytical database for sequence alignment data.

Check out [rhydb.org](https://rhydb.org/) to interactively try out this database engine on a few sample instances.

See the [documentation](documentation/README.md) for usage, the query reference, and how to build, test, and contribute to RhyDB.

For running RhyDB as an HTTP server, see [app/README.md](app/README.md).

## Python Bindings

RhyDB can be embedded in Python via `pip install rhydb` (see [Python Bindings](documentation/python_bindings.md) for the full reference):

```python
from rhydb import Database

db = Database()
db.append_data_from_string("reference_genomes", '{"name": "main", "type": "nucleotide", "sequence": "ACGT"}')
db.query("createTable(sequences, {id := string, country := string, main := nucleotideSequence(reference := main)}, primaryKey := id)")
db.append_data_from_string("sequences", '{"id": "s1", "country": "CH", "main": {"sequence": "ACGA", "insertions": []}}')

# Mutations relative to the reference, returned as a pyarrow.Table
table = db.query("sequences.filter(country = 'CH').mutations(minProportion := 0.5)")
```

# Acknowledgments

Original genome indexing logic with roaring bitmaps by Prof. Neumann: https://db.in.tum.de/~neumann/gi/
