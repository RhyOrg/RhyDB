# RhyDB

High-performance analytical database for sequence alignment data.

Check out [rhydb.org](https://rhydb.org/) to interactively try out this database engine on a few sample instances.

RhyDB is queried with RhyQL, a query language based on [SaneQL](https://www.cidrdb.org/cidr2024/papers/p48-neumann.pdf).

See the [documentation](documentation/README.md) for usage, the query reference, and how to build, test, and contribute to RhyDB.

For running RhyDB as an HTTP server, see [app/README.md](app/README.md).

## Python Bindings

RhyDB provides Python bindings via Cython. The bindings wrap the core C++ `Database` and are installable by `pip install rhydb`.

See [Contributing](documentation/developer/contributing.md#building-python-bindings) for build instructions.

### Usage

```python
from rhydb import Database

# Create a new database
db = Database()

# Or load from a saved state
db = Database("/path/to/saved/database")

# Create a table with a nucleotide sequence column, whose reference is taken
# from the built-in reference_genomes table
db.append_data_from_string(
    "reference_genomes", '{"name": "main", "type": "nucleotide", "sequence": "ACGT..."}'
)
db.query(
    "createTable(sequences, {id := string, country := string, main := nucleotideSequence(reference := main)}, primaryKey := id)"
)

# Append data from file
db.append_data_from_file("sequences", "/path/to/data.ndjson")

# Query data through the RhyQL front-end
table = db.query("sequences.filter(true)")

# Update and delete rows in place
db.query("update(sequences, set := {country := 'Switzerland'}, where := country = 'CH')")
db.query("delete(sequences, where := country.isNull())")

# Save database state
db.save_checkpoint("/path/to/save/directory")
```

# Affiliation and Funding

RhyDB is developed by the [cEvo group](https://bsse.ethz.ch/cevo) at [ETH Zurich](https://ethz.ch/en.html) and the [SIB Swiss Institute of Bioinformatics](https://www.sib.swiss/), together with contributors from other institutions.

We received funding from ETH Zurich, the US CDC's [Office of Advanced Molecular Detection (OAMD)](https://www.cdc.gov/advanced-molecular-detection/index.html), and the NIH through the [Pathogen Data Network](https://pathogendatanetwork.org/).

This resource is supported as a whole or in part by the National Institute Of Allergy And Infectious Diseases of the National Institutes of Health under grant n°[U24AI183840](https://reporter.nih.gov/search/JHbtQB-XeUu8wvs3vUlFFw/project-details/10913643), awarded to the SIB Swiss Institute of Bioinformatics. The content is solely the responsibility of the authors and does not necessarily represent the official views of the National Institutes of Health.

# Acknowledgments

Original genome indexing logic with roaring bitmaps by Prof. Neumann: https://db.in.tum.de/~neumann/gi/
