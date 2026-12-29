# Documentation: Phylogenetic Queries

By default RhyDB does not support phylogeny-based queries. In order to enable these queries a file containing the phylogeny of all (or a subset) of sequences as leaf nodes needs to be imported during pre-processing. The tree file can be specified with the `phyloTreeFilename` field of the preprocessing config. Additionally, to enable querying users must specify which metadata column corresponds to the nodes in the tree file. This should be done by adding the `isPhyloTreeField` to the respective metadata field in the database config.

> **Warning**
>
> Like the `generateLineageIndex` option the `isPhyloTreeField` option can only be applied to metadata fields that are strings. However, unlike the `generateLineageIndex` option the `generateIndex` should NOT be set. (Internally lineage indexes are queried using a bitmap structure, however for phylogenetic queries we use the tree structure directly).

## Tree File Format

We allow users to specify a tree phylogeny using two standard formats: [newick](https://en.wikipedia.org/wiki/Newick_format) and [auspice.json (v2)](https://docs.nextstrain.org/projects/auspice/en/stable/releases/v2.html#new-dataset-json-format). We do not currently support ancestral reassortment graphs. Unlike the standard format we additionally require that **all nodes (internal and leaves) of the tree should be uniquely labelled**.

## Phylogenetic Queries

The functions below are part of RhyQL, see [Query Documentation](query_documentation.md). In the
examples, `COLUMN_NAME` must be the name of a STRING column with `isPhyloTreeField` and a
corresponding tree.

### phyloDescendantOf

Filters sequences to the subset of all sequences that are a child of an internal node in the tree. `INTERNAL_NODE_NAME` must correspond to a node that exists in the linked tree.

```
data.filter(COLUMN_NAME.phyloDescendantOf('INTERNAL_NODE_NAME'))
```

### mostRecentCommonAncestor

```
data.mostRecentCommonAncestor('COLUMN_NAME', printNodesNotInTree:=true)
```

Returns the most recent common ancestor of all sequences of the input table, which can be filtered with a preceding `filter`. If any of these sequences do not exist in the phylogenetic tree they are ignored and the count of such missing sequences is added as a field `missingNodeCount`. Additionally, if desired, a list of all missing nodes can be returned as a comma-separated list by setting `printNodesNotInTree` to true (default is false).

The result of such a query is a single row, where `missingFromTree` is only added if `printNodesNotInTree` is set to true:

```json
{
  "mrcaNode": "MRCA_NODE",
  "mrcaParent": "<parent of MRCA_NODE>",
  "mrcaDepth": "<distance MRCA_NODE-root>",
  "missingNodeCount": "INT",
  "missingFromTree": "MISSING_NODE1,MISSING_NODE2"
}
```

### phyloSubtree

```
data.phyloSubtree('COLUMN_NAME', printNodesNotInTree:=true, contractUnaryNodes:=true)
```

Returns a subtree of all sequences of the input table in newick format (`.nwk`). The subtree is produced from the phylogenetic tree, leaf nodes are only shown in the newick if they are part of the input. Internal nodes are included if they are part of the subtree created from these leaves, where the root is the most recent common ancestor that includes all nodes. By default unary nodes are contracted, to not contract unary nodes (i.e. to better preserve the structure of the subtree) set `contractUnaryNodes` to false.

If any of the sequences do not exist in the phylogenetic tree they are ignored and the count of such missing sequences is added as a field `missingNodeCount`. Additionally, if desired, a list of all missing nodes can be returned as a comma-separated list by setting `printNodesNotInTree` to true (default is false).

The result of such a query is a single row. `subtreeNewick` is a valid nwk string, `missingFromTree` is only added if `printNodesNotInTree` is set to true:

```json
{
  "subtreeNewick": "SUBTREE_NEWICK",
  "missingNodeCount": "INT",
  "missingFromTree": "MISSING_NODE1,MISSING_NODE2"
}
```
