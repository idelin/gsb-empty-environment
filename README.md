# geodesic_surface

Zero-dependency C++20 library for exact shortest geodesics on orientable
two-manifold triangle meshes.

It computes:

- true polyhedral surface distances from one or more sources to every vertex;
- continuous shortest polylines for point-to-point and batch queries;
- unreachable components without mixing them into the distance field;
- explicit errors for non-manifold meshes, inconsistent orientation, and
  zero-area triangles.

The implementation uses continuous Dijkstra window propagation. A window is a
virtual source image plus an interval on a mesh edge. Windows are unfolded
through adjacent triangles, clipped by the exact lower envelope of hyperbolic
distance functions, and processed in increasing distance order. Reflex
vertices generate vertex events, so paths through high-curvature saddles are
represented. Paths are recovered by following the final envelopes backward;
the output is a connected 3D polyline whose segments lie in the returned
triangles.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

CMake targets:

- `geodesic` / `geodesic::geodesic` - static library;
- `geodesic_cli` - OBJ command line utility;
- `geodesic_tests` - analytic regression tests;
- `geodesic_grid_benchmark` - optional benchmark
  (`-DGEODESIC_BUILD_BENCHMARKS=ON`).

Installation exports `geodesicTargets.cmake` and `geodesicConfig.cmake`.

## API

```cpp
#include <geodesic/geodesic.hpp>

std::vector<geodesic::Vec3> vertices = /* ... */;
std::vector<geodesic::Triangle> faces = /* ... */;

geodesic::SurfaceGeodesic geo(vertices, faces);
if (geo.status() != geodesic::Status::ok) {
  // geo.message() contains the diagnostic.
}

geodesic::Source source;
source.point = geodesic::PointOnSurface::fromVertex(0);
source.id = 42;
auto distances = geo.computeDistances({source});

for (std::size_t i = 0; i < distances.distances.size(); ++i) {
  if (distances.reachable[i]) {
    double d = distances.distances[i];
  }
}

auto path = geo.shortestPath(
    geodesic::PointOnSurface::fromVertex(0),
    geodesic::PointOnSurface::fromVertex(100));
// path.points and path.segmentTriangles describe a continuous surface path.
```

Arbitrary points are specified with face-local barycentric coordinates:

```cpp
auto p = geodesic::PointOnSurface::fromBarycentric(face, b0, b1, b2);
```

`b0/b1/b2` are normalized internally. A point on an edge or vertex belongs to
all incident triangles, which is handled automatically.

### Results

`DistanceResult` contains:

- `distances` - finite on reachable vertices and `+inf` otherwise;
- `reachable` - explicit unreachable-component flag;
- `nearestSource` - caller-provided source id of the winning source;
- `component` - mesh component label.

`PathResult` contains:

- `length` - polyline length on the surface;
- `points` - continuous 3D polyline;
- `segmentTriangles[i]` - triangle containing segment
  `points[i] -> points[i+1]`.

### Errors

Construction returns `degenerate_triangle` for zero-area or zero-edge
triangles, `non_manifold_edge` for edges or vertices with more than one
triangle fan, and `non_orientable` when a consistent global orientation does
not exist. Invalid source/query indices return `invalid_source` or
`invalid_query`. A disconnected pair returns `unreachable`. `numeric_failure`
and `resource_limit` are explicit rather than silently returning an
approximation.

## Options

`GeodesicOptions` controls the numerical envelope tolerance, vertex tie
tolerance, reflex-vertex handling, and a window safety limit. The defaults
accept slender triangles; a triangle is rejected only when its area is
numerically zero.

## Command line

```sh
# distances from a vertex, one vertex per output line
geodesic_cli mesh.obj --source 0

# shortest path between two vertices
geodesic_cli mesh.obj --from 0 --to 812
```

OBJ faces may be triangles or polygons; polygons are fan-triangulated. Output
vertices remain in the input coordinate system.

## Numerical and performance notes

- Coordinates are translated by the mesh bounding-box minimum before all
  distance work, preventing loss of precision for meshes translated by
  `1e7` or more.
- Triangle local frames use the longest edge as the baseline and compute
  height from a cross product, avoiding catastrophic cancellation on long,
  slender, obtuse triangles.
- Edge envelopes compare exact lower-distance functions; equal functions are
  coalesced for distance propagation, which keeps planar and developable
  meshes compact.
- Distances and path lengths are returned in double precision. Analytic
  planar, prism, tetrahedron, octahedron, cube, saddle, and thin-triangle
  regression tests are in `tests/test_geodesic.cpp`.

Measured on the bundled benchmark with Apple Clang 21, Release, single core:

| Mesh | Faces | Vertices | Build | Distance solve | Path solve | Peak RSS |
|---|---:|---:|---:|---:|---:|---:|
| regular grid | 304,200 | 152,881 | 0.12 s | 0.47 s | 0.47 s | 250 MiB |

The 304k-face grid result has `4.9e-14` relative error against the analytic
plane diagonal.
