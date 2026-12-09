# ragg — dynamic multidimensional orthogonal range aggregation

A self-contained, header-only C++17 module for the workload in `README.md`:
3–4 dimensional points with `double` weights, 800k initial records and 400k
interleaved insert / delete / weight-delta / closed-rectangle query
operations, with heavily clustered coordinates, many exact duplicates and
weights spanning ~12 orders of magnitude with cancellation.

## Files

- `range_aggregator.hpp` — the embeddable library (single header, no external
  dependencies). Public entry points:
  - `ragg::RangeAggregateIndex<Dim>` — compile-time dimension (`Dim` in
    `[1,4]`; the benchmark hot path uses `<4>`).
  - `ragg::RangeAggregator` — runtime dimension facade (construct with `3` or
    `4`; any other value throws `ragg::RaggError(InvalidDimension)`).
  - `ragg::Aggregate { uint64_t count; double sum; double min_weight;
    double max_weight; }`; empty ranges have `count == 0`, `sum == 0` and
    `min/max = +/-inf`.
  - All mutation/loading calls return `ragg::Status`; `ragg::checkStatus`
    throws `ragg::RaggError` on failure. Queries throw on non-finite bounds;
    inverted bounds (`low[d] > high[d]`) are treated as an empty range.
- `tests/test_range_aggregator.cpp` — ~630k randomized/differential checks
  against a brute-force oracle (edge cases, coincident points, deletes,
  precision history, flat hash parity, all dimensions).
- `bench/bench_range_agg.cpp` — full-scale workload generator, timed fast
  index, sampled brute-force verification (`--verify`), and an optional naive
  linear-scan reference (`--reference`).
- `CMakeLists.txt` — builds `ra_tests` (registered with CTest) and
  `ra_bench`; the library is an `INTERFACE` target `ragg_range_aggregator`.

## Build and run

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/ra_bench                 # canonical 800k + 400k mixed 4D workload
./build/ra_bench --verify        # + sampled oracle correctness checks
./build/ra_bench --reference     # + naive reference / speedup
./build/ra_bench --mix harsh     # query-heavy large-box stress profile
./build/ra_bench --quick         # 200k + 100k iteration profile
```

Direct compile without CMake:

```sh
clang++ -std=c++17 -O3 -I. bench/bench_range_agg.cpp -o ra_bench
clang++ -std=c++17 -O2 -I. tests/test_range_aggregator.cpp -o ra_tests
```

## Example (host embedding)

```cpp
#include "range_aggregator.hpp"
using namespace ragg;

RangeAggregateIndex<4> idx(1'400'000);
idx.bulkLoad(ids.data(), coordsRowMajor.data(), weights.data(), n);
idx.insert(id, coord4.data(), weight);
idx.addWeight(id, delta);
idx.erase(id);
Aggregate a = idx.query(low4.data(), high4.data()); // closed box
// a.count, a.sum (double-double precision), a.min_weight, a.max_weight
```

The runtime facade takes `const double*` coordinates of length `dim` and the
same API; coordinate/weight arrays are row-major for `bulkLoad`.

## Why the requirements hold

- **Exact count / extrema under deletes.** The index is a balanced KD-tree
  whose every node caches `count`, `min`, `max` and a sum over its subtree.
  Each mutation updates the record and recomputes the changed node path
  bottom-up from current children/records; deleted records become tombstones
  whose contribution is neutral. There is no incremental extrema cache that
  can retain a deleted maximum/minimum. A scapegoat-style subtree rebuild
  keeps the tree balanced under adversarial insertion order.
- **Coincident coordinates.** Records are distinct internal ids; split keys
  are the total order `(coordinate[axis], deterministic tie, rid)`, so many
  points at exactly the same coordinate are split and aggregated as
  independent records with correct per-id insert/delete.
- **Sum precision.** Node/query sums are normalized double-double pairs
  (~106-bit mantissa, Knuth two-sum / Dekker addition). Aggregates are
  rebuilt by merging current-weight subtree aggregates rather than applying
  history deltas to a drifting scalar; an independent exponent-bin
  `__int128` accumulator is used by the tests/bench oracle. The mandated
  `1e-11` relative / near-zero absolute tolerance has orders of magnitude
  margin in the randomized precision stress.
- **Edge handling.** Empty boxes and inverted bounds return an empty
  `Aggregate`; deleting an unknown id returns `UnknownId`; duplicate insert
  returns `DuplicateId`; non-finite coordinates/weights/bounds and
  dimensions outside `[1,4]` return `Status` or throw `RaggError`.
- **Memory.** Compact SoA point storage, packed node metadata, a flat
  open-addressing id map and bounded scratch vectors; the full 800k + up to
  400k-record run stays around 260 MiB peak RSS on the reference machine
  (measured with `getrusage` and printed by `ra_bench`), under the 360 MiB
  limit.
- **Single core.** The implementation is single-threaded; query traversal is
  an iterative stack with an O(1) aggregate shortcut for fully covered
  subtrees and exact bounding-box pruning otherwise.

## Metrics

`ra_bench` prints wall and CPU (`std::clock`) timings, throughput, tree
height, node count and peak RSS, plus machine-readable
`RA_BENCH_METRICS ...` lines. `--reference` prints the naive linear-scan
time and the speedup (`RA_BENCH_SPEEDUP ...`).

Note: the development host is a shared 10-core Apple Silicon machine with
sustained high load from concurrent benchmark runs; wall timings vary with
scheduling (including P/E-core migration), while the test suite and the
`--verify` oracle checks are deterministic and always pass.
