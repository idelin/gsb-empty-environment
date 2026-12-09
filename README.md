# GSB Manifold Boolean Component

Zero-third-party-dependency, embeddable C++20 Boolean and topology
reconstruction for closed orientable triangle meshes. It supports union,
intersection and `A - B`, reusable scratch buffers, volume/area metrics,
input validation and strict output topology checks.

Public API: `include/gsb/gsb_boolean.hpp`. Implementation:
`src/gsb_boolean.cpp`. The library uses only the C++ standard library.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Targets include `gsb_boolean`, `gsb_test` (CTest), `gsb_smoke`,
`gsb_overlap_debug` and `gsb_bench`.

The benchmark generates two level-6 recursively subdivided boxes with 49,152
triangles each (98,304 total), including large coplanar overlap, collinear
edges and shifted contact curves:

```sh
./build/gsb_bench 6 1 10
```

It verifies `V(U)+V(I)=V(A)+V(B)` and `V(A-B)+V(I)=V(A)`.

If `/usr/bin/ar` is an inactive Xcode shim, configure with the real Command Line
Tools tools:

```sh
cmake -S . -B build-cmake -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER="$(command -v clang++)" \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

## Usage

```cpp
#include "gsb/gsb_boolean.hpp"

gsb::Mesh a, b;
// Fill vertices and uint32 triangle indices.

gsb::EngineConfig config;
gsb::BooleanEngine engine(config);
gsb::Workspace workspace(config); // Reuse across high-frequency calls.
gsb::Mesh result;                 // Reuse when possible.
gsb::Metrics metrics;

gsb::Status status = engine.execute(
    a, b, gsb::BooleanOp::Union, result, metrics, &workspace);
```

Warm up once with a representative pair so retained workspace/output capacity
is ready for steady repeated calls. `Workspace::approximateBytes()` reports
retained scratch capacity. A one-shot `gsb::booleanOperation` helper and a
stable C ABI (`gsb_create`, `gsb_execute`, `gsb_result_release`,
`gsb_destroy`) are also provided.

## Verification coverage

- Fully separated, nested/contained and identical meshes; identical difference
  returns an empty mesh.
- Large strict coplanar overlap, face-to-face contact and point contact.
- Zero-volume tangent contact and empty intersection/difference cases.
- Non-finite coordinates, out-of-range indices, open edges, non-manifold edges
  and inconsistent orientation are rejected.
- Overlapping spheres satisfy volume additivity; a 3,072-triangle torus checks
  genus-zero Euler validation and disjoint high-genus union.
- CTest passes and the test binary is clean under Clang ASan+UBSan in the
  development environment.

## Pipeline

1. Validate finite coordinates, indices, edges, winding, vertex links and
   per-component Euler characteristic.
2. Build compact AABB BVHs.
3. Enumerate BVH leaf pairs and compute triangle intersections: plane-line
   interval overlap for non-coplanar pairs and convex 2D polygon clipping for
   coplanar overlaps.
4. Build per-source-triangle planar line arrangements, triangulate convex cells
   and create candidates with shared cut anchors.
5. Classify candidates with BVH ray winding; handle coplanar same/opposite
   contacts explicitly.
6. Apply the union/intersection/difference selection table and reverse B
   orientation for `A - B`.
7. Weld tight intersection anchors, compact vertices and synchronize T-junctions.
8. Merge connected coplanar patches, reconstruct boundary loops and run final
   manifold validation. If a dense collinear reconstruction is rejected, retain
   the safe pre-merge manifold triangulation.
9. Normalize outward orientation and compute compensated volume/area.

Coordinates are original input coordinates or computed plane/intersection
points. Default weld tolerance is `1e-11` at unit scale; geometric tolerances
are scale-aware.

## Threading

The implementation is deterministic and single-threaded. A `BooleanEngine`
or `Workspace` instance is not safe for concurrent use; use separate instances
or an external lock for parallel pairs.

`tools/inspect_obj.js` is an optional dependency-free Node.js OBJ topology
inspector used during development; it is not part of the C++ component.
