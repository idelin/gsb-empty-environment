# Exact planar Minkowski sum for non-convex holed regions

Self-contained C++20 API and implementation with no third-party dependencies,
no global mutable state, and no dynamic allocation in the steady-state
`compute()` path after workspace capacity has been established.

## Features

- Adaptive exact orientation predicates based on floating-point expansions.
- Region normalization for shells, holes, islands, illegal input winding,
  repeated vertices, and zero-length edges.
- Convex/convex fast path in output-linear time.
- General non-convex convolution, robust intersection splitting, vertex
  welding, winding-number classification, boundary chaining, collinear-edge
  elimination, and nesting/component reconstruction.
- Point, segment, and segment/segment degenerate cases.
- Rejection of non-finite coordinates, self-intersecting loops, and
  touching/crossing input loops.
- Reusable `msum::Solver` workspace and reusable `msum::Result`.

Output loops are material-on-the-left.  Even-depth shells are counter-clockwise;
odd-depth holes are clockwise.  `Loop::parent` is the immediate containing loop,
`Loop::component` is the connected component, and each `Component` lists its
immediate holes.  An island inside a hole is a separate component with its own
holes.

## Integration

```cpp
#include "msum/exact_minkowski.hpp"

msum::Solver solver;   // one instance per thread
msum::Result result;   // retain across calls

msum::Region a;        // any number of loops, any input winding
msum::Region b;
// fill a.contours, b.contours ...

msum::Capacity cap;
cap.input_vertices = 40000;
cap.convolution_segments = 1000000;
cap.arrangement_segments = 4000000;
cap.output_vertices = 400000;
cap.output_loops = 1000;
solver.reserve(cap);   // optional high-water mark

const auto status = solver.compute(a, b, result);
if (status != msum::Status::ok) {
    // status_message(status)
}
// result.loops, result.components, result.area, result.perimeter
```

`Polygon` is a convenience form for one shell plus holes.  `PolygonView` and
`RegionView` accept non-owning arrays for ABI or foreign-language hosts.

### Allocation behavior

`Solver::stats().workspace_expansions` increments only when an internal vector
increases capacity.  Repeated calls with the same or smaller geometry leave it
unchanged; the benchmark reports this after a warm-up call.  Reuse the `Result`
object as well.

One solver instance is not safe for concurrent calls.  Use one solver per
worker thread; there is no library-global mutable state.

## Correctness mechanisms

1. Clean input loops, check finiteness/simplicity, classify containment parity,
   and repair winding to material-on-the-left.
2. Convex/convex inputs use edge-angle merging and bypass the arrangement.
3. Build oriented convolution candidates, merge coincident candidates, split
   all intersections, and weld coincident points with a few-ULP tolerance.
4. Sweep the active vertical order with an augmented treap.  Prefix winding
   values classify each split edge; only zero/non-zero material transitions
   become output boundary pieces.
5. Pair pieces by angle at multi-way vertices, remove collinear vertices, re-
   orient loops by nesting depth, and accumulate area/perimeter with compensated
   summation.

The orientation predicate uses a filtered fast determinant and falls back to an
exact non-overlapping expansion.  This protects parallel edges, high-multiplicity
common points, and very narrow surviving gaps.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/msum_bench
```

Tests cover convex/convex, point translation, L-shaped sums, disappearing and
preserved holes, segment sweeps, nested shells/holes/islands, illegal winding,
self-intersection, and non-finite input.  Output checks cover orientation,
absence of proper self-crossings, and absence of redundant collinear vertices.

Development-host benchmark:

```text
convex-20000         vertices=20000/20000 per-call≈24 ms steady-expansions=0
nonconvex-L          vertices=6/6             per-call≈0.04 ms steady-expansions=0
```

## Complexity and scope

The convex fast path is output-linear plus edge sorting.  The general non-convex
candidate set is proportional to edge/vertex pairs.  Dense pairs of arbitrary
20k-vertex non-convex polygons can have quadratic candidate *and output*
complexity; no exact arrangement backend can guarantee 360 ms for that worst
case.  For such workloads, feed convex pieces from the host decomposition, keep
one operand small (machine tool, robot footprint), or use the convex fast path.

The backend deliberately favors exact topology, deterministic handling of
high-multiplicity degeneracies, and allocation-free steady-state operation over
silently approximating an over-complex convolution.
