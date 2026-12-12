# roofskel

纯标准库 C++20 直骨架与等距内偏多边形库，支持任意非凸外环、多层嵌套孔洞、
平行对边同时湮灭、同刻多事件与极窄缝隙；无第三方依赖。

`roofskel` is a dependency-free C++20 library for straight skeletons and
inward offset polygons of arbitrary non-convex polygons with holes.  It uses an
event-driven wavefront with lazy candidate scheduling and extended-precision
geometry.  The only build requirements are a C++20 compiler and CMake.

## Features

- Full straight-skeleton graph: event-node coordinates, event times, vertex
  traces, face/edge identifiers, and flat ridge edges produced by parallel
  collapses.
- Valid closed offset rings for any requested non-negative distance table.
- Simultaneous edge/vertex events, parallel edge annihilation, contour
  splitting and merging, and nested input rings.
- Robustness checks for non-finite coordinates, zero-area or self-intersecting
  rings, intersecting contours, invalid nesting, and negative/non-finite offset
  distances.
- Deterministic output and an `O(n)` working graph.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Targets:

- `roofskel`: static geometry library
- `roofskel_cli` (binary name `roofskel`): command-line driver
- `roofskel_tests`: deterministic self-tests
- `roofskel_benchmark`: benchmark (`ROOFSKEL_BUILD_BENCHMARK=ON`)

## Library API

```cpp
#include <roofskel/straight_skeleton.hpp>

roofskel::Polygon polygon;
polygon.outer = {{0, 0}, {4, 0}, {4, 2}, {2, 2}, {2, 4}, {0, 4}};
polygon.holes = {};

roofskel::Options options;
options.validate_output = true;  // optional O(m^2) output sanity check

auto result = roofskel::build(polygon, {0.25, 1.0}, options);
if (!result.ok()) {
  // result.status.code, result.status.message
  return;
}

for (const auto& node : result.skeleton.nodes) {
  // node.id, node.point, node.time
}
for (const auto& edge : result.skeleton.edges) {
  // edge.from, edge.to, edge.face_left, edge.face_right,
  // edge.birth_time, edge.death_time
}
for (const auto& offset : result.skeleton.offsets) {
  // offset.distance, offset.area, offset.rings
}
```

Input rings may be clockwise or counter-clockwise.  The library normalizes
them so material is on the left.  Ring nesting is interpreted by even-odd
parity: the outer contour is material, a ring inside it is a hole, a ring
inside that hole is an island, and so on.  Offset rings preserve the
material-left orientation, so holes have negative signed area.

`OffsetPolygon::area` is the signed sum of its ring areas, equal to the area of
the surviving material region.  Every requested distance is returned in the
same order as the input table.  Distances beyond the collapse time produce no
rings.

## Command-line format

Whitespace-separated input:

```text
outer_count x0 y0 x1 y1 ...
hole_count
hole_count x0 y0 x1 y1 ...      # repeated hole_count times
offset_count d0 d1 ...
```

The keywords `OUTER`, `HOLES`, and `OFFSETS` are accepted instead of the
corresponding integer count.

Example:

```text
4 0 0 10 0 10 10 0 10
1
4 3 3 7 3 7 7 3 7
3 0.5 1.0 1.5
```

## Implementation notes

- Geometry is constructed in `long double`; public coordinates and areas use
  `double`.
- Event and node identities are canonicalized numerically, so simultaneous
  collapses produce one shared skeleton node rather than duplicate
  near-coincident nodes.
- When a region collapses into a segment, the segment is emitted as a flat
  skeleton edge with equal birth and death times.  This covers rectangular
  ridge caps and annulus centerlines.
- Candidates are stored per active feature (`O(n)` memory) and lazily
  invalidated; they are not materialized as an `O(n^2)` event list.
- `Options::max_events` is a hard safety limit.  Degenerate simultaneous-event
  chains are additionally bounded and finalized as a flat ridge network.

Representative single-core Release measurements on the development machine
(`roofskel_benchmark`):

- 5,000-vertex reflex polygon, 64 distances: about 0.3 s, 18 MiB peak RSS.
- 10,000-vertex reflex polygon, 128 distances: about 1.1 s, 53 MiB peak RSS.

## Self-test coverage

The tests cover triangles, non-square rectangles, L/U-shaped split events,
square annuli with simultaneous corner events, nested island rings, sub-micron
gaps between holes, invalid/self-intersecting input, negative offsets, collinear
input vertices, and randomized reflex polygons.  Axis-aligned reference areas
are checked to a relative tolerance below `1e-11`.
