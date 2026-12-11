# poset_cover

Zero-dependency C++20 header-only library for minimum chain decomposition and
maximum antichain construction on a DAG under transitive reachability.

## Interface

```cpp
#include "poset_cover/poset_cover.hpp"

auto result = poset_cover::solve(vertex_count, edges);
if (result.status == poset_cover::Status::InvalidVertex) {
    // An endpoint is outside [0, vertex_count).
} else if (result.status == poset_cover::Status::CyclicGraph) {
    // The input contains a directed cycle, including a self-loop.
}

// result.chains: vertex-disjoint chains covering every vertex exactly once.
// result.antichain: pairwise mutually unreachable vertices.
// result.chains.size() == result.antichain.size() on success.
```

Vertices are zero-based integers. Repeated edges are accepted and deduplicated.

## Algorithm

The implementation:

1. Validates endpoints and detects cycles with Kahn topological sorting.
2. Uses implicit transitive reachability DFS on the original sparse DAG; no
   quadratic transitive-closure matrix is stored.
3. Finds a maximum bipartite matching on the strict reachability relation with
   a layered Hopcroft-Karp style search.
4. Reconstructs chains from the matching.
5. Applies König alternating reachability to construct a maximum antichain.

By Dilworth's theorem, the resulting chain count and antichain cardinality are
equal and both optimal.

The algorithm does not store the transitive closure. Its primary working set
is linear in the input graph: adjacency storage, topological order, matching
arrays, layer marks, DFS stacks, and the output chain/antichain arrays. For the
100,000-vertex / 1,000,000-edge target, the fixed graph and algorithm arrays are
designed to remain comfortably below the 256 MiB working-memory limit.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/poset_cover_tests
./build/poset_cover_tests benchmark
```

The benchmark accepts optional overrides:

```sh
POSET_BENCH_N=100000 POSET_BENCH_M=1000000 \
  ./build/poset_cover_tests benchmark
```

Set `POSET_BENCH_VALIDATE=1` to run full certificate validation during the
benchmark; normal benchmark timing excludes test-only verification.

## CMake integration

Add this directory with `add_subdirectory(...)` and link the interface target:

```cmake
add_subdirectory(poset_cover)
target_link_libraries(your_target PRIVATE poset_cover::poset_cover)
```
