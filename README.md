# GSB Rectangle Union Engine

C++20 standard-library-only component for exact union area and merged outer-boundary
perimeter of up to 5,000,000 integer axis-aligned rectangles. The coordinate domain
is `[-1_000_000_000, 1_000_000_000]`; reversed rectangles and out-of-domain
coordinates return a structured error instead of producing undefined results.

The implementation uses coordinate compression and two ordered sweep lines with a
compact coverage segment tree. It does not rasterize the coordinate plane and does
not use pairwise rectangle intersection. All accumulated metrics use the portable
`gsb::Exact128` type; products are expanded with 32-bit limbs and never rely on a
64-bit multiplication or a compiler `__int128` extension.

## Build And Test

```sh
cmake -S . -B build-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build-rel --parallel 4
ctest --test-dir build-rel --output-on-failure
```

The CMake target `gsb_rect_union` is a static archive with a public header in
`include/gsb/`. On Linux, `-DGSB_STATIC_LINK=ON` adds `-static`,
`-static-libgcc`, and `-static-libstdc++` to the executable targets. The library
itself depends only on the C++ standard library.

One-command validation (tests, baseline comparison, and optional 5M benchmark):

```sh
chmod +x scripts/run_validation.sh
RUN_FIVE_MILLION=0 ./scripts/run_validation.sh
RUN_FIVE_MILLION=1 ./scripts/run_validation.sh
```

## Input Format

The CLI accepts whitespace-separated decimal integers:

```text
N
x0 y0 x1 y1
...
```

Rectangles use the closed coordinate convention `[x0, x1] × [y0, y1]`. Valid
rectangles satisfy `x0 <= x1` and `y0 <= y1`; `x0 == x1` or `y0 == y1` is a
degenerate line segment, and `x0 == x1 && y0 == y1` is a point.

## CLI

```sh
build-rel/rect_union_cli --input rectangles.txt --format pair
build-rel/rect_union_cli --input rectangles.txt --format json
build-rel/rect_union_cli sliding \
  --input rectangles.txt --window 100000 --step 10000 --format jsonl
```

`pair` prints exactly two decimal integers: `area perimeter`. `json` and `text`
also expose vertical/horizontal perimeter components and event-group counts.

Invalid input exits with status `1` and reports the zero-based rectangle index and
reason on stderr.

## Library API

```cpp
#include <gsb/rect_union.hpp>

std::vector<gsb::Rect> rectangles;
// Populate rectangles...

gsb::UnionResult result = gsb::calculate_union(std::move(rectangles));
if (!result.ok) {
    // result.error.code / result.error.index / result.error.message
}

const std::string area = result.metrics.area.to_decimal();
const std::string perimeter = result.metrics.perimeter().to_decimal();
```

A non-owning span overload is also available:

```cpp
gsb::UnionResult result = gsb::calculate_union(std::span<const gsb::Rect>(rectangles));
```

Fixed-step sliding windows over an ordered rectangle sequence:

```cpp
std::vector<gsb::WindowMetrics> windows =
    gsb::sliding_windows(rectangles, /*window_size=*/1'000'000, /*step=*/100'000);
```

Each window removes the preceding step block and appends the next step block; the
exact batch solver is invoked for the current window. The CLI `sliding` mode emits
one JSONL record per window.

## Geometry Semantics

- Area is the exact measure of the union of positive-area rectangles; degenerate
  segments and points contribute zero area.
- Perimeter is the merged boundary length from the sweep event model. Overlapping
  and fully duplicate rectangles are deduplicated by coverage counts; touching
  edges are merged. The reported perimeter includes exposed outer boundaries and
  hole contours.
- A standalone zero-width or zero-height segment is handled as a degenerate
  rectangle with two coincident edges, so its event perimeter is twice its length.
  Overlapping degenerate segments at the same coordinate are union-deduplicated.
- Same-coordinate events are ordered with starts before ends and processed as one
  group, preventing transient removal/addition order from creating false edges.

## Algorithm And Memory

For each orientation:

1. Collect and sort the transverse endpoint coordinates and map them to compact
   ranks.
2. Order longitudinal start events by the lower coordinate and end events by the
   upper coordinate, then merge the two ordered streams.
3. Maintain coverage counts and covered coordinate length in a compact segment tree
   over elementary compressed intervals.
4. The X sweep accumulates `dx * covered_y` for area and the union-length changes
   at X events for vertical boundary length.
5. The Y sweep symmetrically accumulates horizontal boundary length.

The tree stores leaf coverage separately from internal coverage/length arrays and
uses a preorder internal-node layout. Peak memory is `O(N)` with a small constant;
there is no `N × coordinate-range` grid and no `O(N²)` intersection phase.

## Verification

- `rect_union_tests` contains 754 checks, including:
  - portable 128-bit multiplication and accumulation;
  - the full `[-1e9, 1e9]` bounding rectangle;
  - overlap, touching, holes, and 1,000 identical rectangles;
  - vertical/horizontal/point degenerate cases and overlapping lines;
  - reversed X/Y coordinates and error indices;
  - 240 deterministic random cases compared against an independent unit-grid brute
    force oracle.
- `ctest` passes.

Representative local pressure result on an Apple Silicon machine with Apple
Clang 21, Release build, single-threaded algorithm:

```text
rect_union_bench --count 5000000 --mode random --seed 20261211
GSB_BENCH count=5000000 mode=random seed=20261211 elapsed_ms=37496.1
peak_rss_bytes=379207680 peak_rss_mib=361.641
area=3999984672147452071 perimeter=8002771208
x_groups=9914181 y_groups=9871493
```

A repeated clean run reported `41058.1 ms` and `379158528` RSS bytes, so the
working set remains below 400 MiB with run-to-run timing variation.

The bundled discrete compressed-strip brute baseline is in
`tools/compare_baseline.cpp`. It scans every compressed X strip and merges all
active Y intervals:

```text
count=2000  baseline_ms=122.131  engine_ms=2.20354   speedup=55.4248  area_match=1
count=10000 baseline_ms=3359.290 engine_ms=13.84030  speedup=242.718  area_match=1
count=20000 baseline_ms=14939.300 engine_ms=31.64170  speedup=472.139  area_match=1
```

The baseline is `O(Ux · N)` plus per-strip interval sorting, while the sweep is
`O(N log N)` and uses O(N) memory; the measured speedup increases with size.
