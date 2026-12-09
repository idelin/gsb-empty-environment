# GSB NURBS Intersection Component

Zero-third-party-dependency, embeddable C++20 component for pairwise high-order
NURBS surface intersection, synchronized parameter correspondence, trimming,
closed-loop extraction, isolated contacts and singular branch topology.

The public umbrella header is `include/gsb/gsb.hpp`. The implementation is
header-only and uses only the C++ standard library.

## Build and verification

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/bench_gsb --scene all --iterations 51
```

The CTest suite in `tests/test_gsb.cpp` contains 2290 assertions covering:

- Degree 1–5 non-uniform NURBS, repeated internal knots and reduced continuity.
- Positive rational weights spanning six orders of magnitude.
- Open intersection arcs and high-precision A/B parameter correspondence.
- Internal closed rings and cyclic graph edges.
- Low-angle grazing intersections.
- Four-way saddle junctions and cusp turnaround.
- Isolated tangential contacts.
- Outer/hole multi-connected trim domains and trim-boundary nodes.
- Exact identical overlap patches.
- Disjoint surfaces and degenerate pole controls.
- Invalid degree, knot vector, weight and finite-control-point input.
- Reused `Workspace`/`IntersectionResult` steady-state zero heap allocation.

The suite also runs cleanly under AddressSanitizer plus
UndefinedBehaviorSanitizer with Apple Clang 21 on macOS/arm64.

In the shared development container used for validation, the Release benchmark
medians were approximately: ring `73 ms`, saddle `96 ms`, cusp `138 ms`,
trimmed ring `84 ms`, and degree-five rational plane `20 ms`; all were below
the `380 ms` target. The host had very high unrelated load during some runs,
so p95/max values are reported by `bench_gsb`.

## Minimal embedding example

```cpp
#include "gsb/gsb.hpp"

gsb::NurbsSurface surfaceA;
gsb::NurbsSurface surfaceB;
// Fill degreeU/degreeV, knotsU/knotsV, controlU/controlV,
// controlPoints, weights and optional trimLoops.

gsb::IntersectionOptions options;
options.meshResolutionU = 96;
options.meshResolutionV = 96;

gsb::Workspace workspace;       // Reuse for repeated pairs.
gsb::IntersectionResult result; // Reuse to retain sample capacities.

const gsb::SolveStatus status =
    gsb::intersectSurfaces(surfaceA, surfaceB, options, workspace, result);

if (status != gsb::SolveStatus::Ok) {
    // result.error contains the validation/numerical failure.
}

for (const gsb::IntersectionCurve& curve : result.curves) {
    for (const gsb::CorrespondenceSample& sample : curve.samples) {
        // sample.point is the 3D intersection.
        // sample.uA/vA and sample.uB/vB are synchronized parameters.
        // sample.residual is |S_A(uA,vA) - S_B(uB,vB)|.
    }
}

for (const gsb::TopologyNode& node : result.nodes) {
    // node.kind, node.position and node.incidentEdges describe the graph.
}
for (const gsb::TopologyEdge& edge : result.edges) {
    // edge.startNode/endNode/curveId connect curves and topology nodes.
}
```

For high-frequency calls, construct one `Workspace` and one
`IntersectionResult`, call `intersectSurfaces` repeatedly, and keep the same
option object when possible. Warm-up calls grow retained vectors; the included
allocation test verifies zero `operator new` calls during 20 subsequent solves
on the same ring pair.

## Data conventions

- `degreeU` and `degreeV` are polynomial B-spline degrees in `[1, 5]`.
  If a host uses mathematical order `k`, pass `degree = k - 1`.
- For `controlCount` controls and degree `p`, the knot vector length is
  `controlCount + p + 1`.
- Knots must be finite and non-decreasing. Repeated internal knots are
  supported and intentionally reduce continuity.
- Every weight must be finite and strictly positive.
- Control points must be finite `Vec3` values.
- A trim loop is a closed ordered list of parameter-space `Vec2` points.
  Multiple loops use combined even-odd containment; an outer loop plus inner
  hole loops represents multi-connected trimming. Boundary points are accepted
  as valid domain limits.
- The public result separates sampled curves, topology nodes/edges, isolated
  contacts and overlap regions.

## Algorithm outline

1. Validate all surface and trim inputs before numerical work.
2. Tessellate each NURBS surface into a triangle mesh and build a BVH.
3. Find triangle-intersection seeds and nearby tangent/proximity seeds.
4. Refine seeds with a damped four-parameter minimum-norm Gauss-Newton solve
   for `S_A(uA,vA) - S_B(uB,vB) = 0`.
5. Continue along the intersection tangent using synchronized parameter
   predictors, adaptive step rejection and Newton refinement.
6. Detect near-tangent crossings along trace chords, refine singular sites,
   probe local branches, cluster outgoing directions and trace each branch.
7. Clip traces against the surface parameter rectangles and all trim loops;
   solve boundary-truncation points with the intersection equations plus a
   trim-line constraint.
8. Merge cyclic seam pieces for trimmed closed loops, deduplicate duplicate
   branch arcs, classify singular nodes by degree/geometry and assemble the
   unambiguous node/edge graph.
9. Use an exact data-equality fast path for identical overlapping patches and
   report their boundary curves and overlap regions.

The numerical target is double-precision correspondence; the validation suite
observes residuals and relative coordinate errors around machine precision
(typically `1e-15`). Increase `meshResolutionU/V` or reduce
`traceSpacingFactor` for unusually small features.

## Source layout

- `include/gsb/math.hpp`: `Vec2`, `Vec3`, boxes and linear helpers.
- `include/gsb/nurbs.hpp`: validation, Cox–de Boor basis, rational evaluation,
  trim containment.
- `include/gsb/result.hpp`: public result/options and reusable workspace.
- `include/gsb/engine.hpp`: tessellation, BVH, triangle intersection/distance.
- `include/gsb/engine_refine.hpp`: Newton refinement and singular refinement.
- `include/gsb/engine_clip.hpp`: trim events, boundary constraints and clipping.
- `include/gsb/engine_trace.hpp`: continuation and singular branch tracing.
- `include/gsb/engine_solve.hpp`: orchestration and topology assembly.
- `include/gsb/gsb.hpp`: single umbrella include.
- `tests/test_gsb.cpp` and `tests/scenes.hpp`: acceptance/edge tests and scenes.
- `bench/bench_gsb.cpp`: reusable-workspace timing benchmark.
