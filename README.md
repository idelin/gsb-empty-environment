# GSB Graph Canonicalization Engine

Pure C++20 graph library and CLI for vertex-colored undirected sparse graphs.
It produces a deterministic canonical vertex ordering, a machine-readable
canonical sparse form, a bijection certificate between two graphs, an explicit
non-isomorphic status, and the exact color-preserving automorphism group order
as an arbitrary-precision decimal integer.

The project has no third-party dependencies. The only build requirement is a
C++20 compiler and CMake 3.16 or newer.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The default build creates:

- `build/libgsb_graph.a`: reusable static library and public headers in
  `include/gsb/`.
- `build/gsb_canonical`: command-line tool.
- `build/gsb_tests`: differential and structural tests.
- `build/gsb_benchmark`: large graph generators and verification mode.

Use `-DGSB_BUILD_TESTS=OFF` or `-DGSB_BUILD_BENCHMARKS=OFF` to disable optional
targets.

## Input Format

The CLI accepts whitespace-separated integers in this format:

```text
GSB-GRAPH-V1
<vertex-count> <edge-count>
<color of vertex 0> ... <color of vertex N-1>
<u> <v>
...
```

The magic line is optional. A file may instead begin directly with
`<vertex-count> <edge-count>`. Colors are signed 64-bit categorical labels;
equal colors are preserved by isomorphism. Vertex ids are zero-based.

Example:

```text
GSB-GRAPH-V1
4 3
0 0 0 0
0 1
0 2
0 3
```

## Command Line

Canonicalize one graph:

```sh
./build/gsb_canonical canonical examples/star4.txt
./build/gsb_canonical canonical examples/star4.txt --format text
```

Compare two graphs and emit a certificate when isomorphic:

```sh
./build/gsb_canonical compare examples/c4.txt examples/c4_perm.txt
./build/gsb_canonical compare examples/c4.txt examples/c4_perm.txt --format text
```

Normalization options:

- `--duplicates dedup|error`: deduplicate repeated undirected edges (default
  `dedup`) or reject them.
- `--self-loops reject|remove`: reject self-loops (default) or remove them
  before solving.

Out-of-range endpoints and a color table whose length differs from the vertex
count always return an input error. JSON output contains `ok`, `error`,
`status`, `canonical_order`, `canonical_rank`, `canonical_colors`,
`canonical_edges`, `automorphism_order`, search statistics, and elapsed time.
`canonical_edges` is a sorted list of `[canonical-u, canonical-v]` pairs.

A successful `compare` result has status `isomorphic` or `non_isomorphic`;
input failures use exit code `2`, while solver/internal failures use `1`.

## C++ API

```cpp
#include "gsb/graph.hpp"

using namespace gsb;

GraphInput input;
input.vertexCount = n;
input.colors = colors;          // std::vector<int64_t>
input.edges = {{0, 1}, {1, 2}}; // int64 endpoints, validated later

LoadResult loaded = Graph::load(input, LoadOptions{});
if (!loaded.ok) {
  // loaded.error describes the canonical validation failure.
}

CanonicalResult canonical = canonicalize(loaded.graph);
// canonical.canonicalOrder[position] == original vertex at canonical position
// canonical.canonicalRank[originalVertex] == canonical position
// canonical.canonicalEdges are sorted packed canonical edges.
// canonical.automorphismOrder.decimal() is the exact group order.

CompareResult comparison = compareGraphs(leftGraph, rightGraph);
if (comparison.isomorphic) {
  // comparison.certificate[leftVertex] == rightVertex
}
```

`sameCanonicalForm(left, right)` compares the exact canonical color sequence and
sorted sparse edge code. The certificate is derived by aligning equal canonical
positions. Every certificate is a bijection preserving colors and all undirected
edges.

## Algorithm

The solver is exact rather than heuristic:

1. Validate ids and color-table length; normalize undirected edge orientation,
   duplicates, and self-loops according to the selected policy.
2. Find connected components. Canonical component codes are sorted, identical
   components are multiplied by `k!`, and each component automorphism order is
   combined with the disconnected wreath-product factor.
3. Canonicalize trees using center rooting, bottom-up rooted-tree type
   interning, lexicographic child ordering, and exact orbit-stabilizer group
   formulas for one or two centers.
4. Handle colored cycles with Booth minimal rotation and KMP reflection
   detection; group order is `rotations` or `2 * rotations`.
5. Reconstruct hypercubes from root/neighbor BFS distance vectors, verify the
   binary coordinate image and every edge, and use `2^d * d!` for uniformly
   colored cubes.
6. Reconstruct rectangular grids from corner BFS distances, verify Manhattan
   adjacency, and use the path-product group order `4` or `8` for square grids.
7. Split color-aware open/closed twin classes. Their arbitrary internal
   permutations contribute `s!`; the contracted weighted colored graph is
   solved recursively and the factors are lifted back.
8. For the remaining graph, use color refinement with color, degree, and
   triangle invariants, followed by individualization-refinement partition
   backtracking. Candidate cells are explored exactly; stable singleton
   partitions yield the canonical sparse code. Automorphism counting restricts
   fixed WL classes and enumerates only non-singleton class mappings with exact
   adjacency checks.

Graph isomorphism and canonical labeling are exponential in the worst case, as
expected for the general problem. The layered invariants and decomposition are
designed to avoid the naive `n!` search on sparse regular graphs, symmetric
blocks, disconnected repeated components, isolated vertices, trees, cycles,
grids, and hypercubes.

## Large-Scale Checks

The benchmark tool includes deterministic generators at the requested scale:

```sh
./build/gsb_benchmark all
./build/gsb_benchmark verify all
```

Families include 50,000 isolated vertices, 25,000 disjoint edges, 1,000 star
components, a 32,767-vertex perfect binary tree, 5,000 K10 components, a
50,000-vertex cycle, a 200x250 grid, Q15 with 32,768 vertices and 245,760
edges, a 32-color 299,975-edge random graph, 2,500 disjoint K10,10 blocks, a
50,000-leaf star, and a K6,49,994 graph with 299,964 edges.

`verify all` randomly relabels every generated graph, reruns comparison,
validates the returned certificate as a bijection, and checks that both sides
report the same automorphism order. The differential test suite additionally
compares 500 randomized small colored graphs against independent permutation
enumeration for isomorphism and exact automorphism counts.

## Memory and Integer Size

Adjacency is stored as sorted `uint32_t` lists and edges as packed pairs, so
the graph itself uses `O(n + m)` machine words. Group orders can contain more
than 64 bits (for example `50000!` has 213,237 decimal digits); `BigUint` is a
small standard-library-only base-10^9 arbitrary-precision integer. Large
benchmark runs stay well below the 256 MiB working-set target in the provided
environment.
