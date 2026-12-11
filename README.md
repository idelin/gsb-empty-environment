# Persistent Homology (C++20, zero dependencies)

`persistent_homology` is a compact C++20 library for exact persistent homology
of filtered simplicial complexes in dimensions 0 through 3, over `F_2` or any
prime field `F_p`.  It returns all finite zero-, one-, and two-dimensional
`[birth, death)` intervals and the multiplicities of essential classes.

The implementation uses a sparse coboundary reduction with clearing, processes
dimensions from low to high, and recovers essential-class counts from exact
rank identities.  It does not construct a dense boundary matrix, so it avoids
the column-fill blow-up of a conventional full boundary-matrix reduction.
Arithmetic is exact in the requested prime field.

## Build and link

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Use the library from another CMake project:

```cmake
add_subdirectory(path/to/persistent_homology)
target_link_libraries(my_app PRIVATE gsb::persistent_homology)
```

The project also installs a package config, so after installation:

```cmake
find_package(persistent_homology 1 REQUIRED)
target_link_libraries(my_app PRIVATE gsb::persistent_homology)
```

## API

```cpp
#include <gsb/persistent_homology.hpp>

#include <vector>

using namespace gsb::persistence;

std::vector<Simplex> cells{
    Simplex{{0}, 0.0},
    Simplex{{1}, 0.0},
    Simplex{{2}, 0.0},
    Simplex{{0, 1}, 1.0},
    Simplex{{1, 2}, 2.0},
    Simplex{{0, 2}, 3.0},
    Simplex{{0, 1, 2}, 4.0},
};

Result result = compute(cells, 3);  // coefficient field F_3
if (!result.ok()) {
    // result.status is a stable ErrorCode.
    return;
}

for (const Interval& interval : result.barcode.finite[1]) {
    // interval.birth, interval.death
}
const std::uint64_t essential_h0 = result.barcode.infinite[0];
const std::uint64_t essential_h1 = result.barcode.infinite[1];
const std::uint64_t essential_h2 = result.barcode.infinite[2];
```

`compute(std::span<Simplex>, p)` is the large-input entry point.  It sorts the
four vertex slots of each record in place but never changes record order; the
caller can reuse the input vector afterwards.  `compute_copy` is a convenience
overload for immutable or const input.

## Input contract

- A `Simplex` has one to four vertices and a finite `double` filtration value.
  It is exactly 24 bytes, including an unused-slot sentinel.  Vertices may be
  supplied in any order and are canonicalized by `compute`.
- Vertex ids must be in `[0, 2^32 - 2]`; `kNoVertex` (`0xffffffff`) is the
  unused-slot sentinel.
- Every simplex of dimension `d > 0` must have all `d + 1` codimension-one
  faces in the input.  This recursively guarantees the full downward closure.
- Duplicate simplices are forbidden, independent of their filtration values.
- The filtration must be monotone: for every simplex `sigma` and every face
  `tau`, `filtration(tau) <= filtration(sigma)`.  Equality is allowed and is
  handled deterministically by dimension and lexicographic vertex order.
- The field order must be a prime in `[2, 2^32 - 1]`.

Finite intervals with `birth == death` are zero-length transients and are
omitted.  Remaining intervals are sorted by `(birth, death)`.  The interval
multiset is exact and independent of hash or tie-breaking details.

## Error codes

| `ErrorCode` | Meaning |
| --- | --- |
| `ok` | Success. |
| `invalid_argument` | Empty simplex, repeated vertex, or malformed slot layout. |
| `missing_face` | A codimension-one face is absent. |
| `duplicate_simplex` | Two records describe the same simplex. |
| `non_monotone_filtration` | A face is heavier than a coface. |
| `composite_modulus` | The requested field order is not prime. |
| `unsupported_dimension` | The simplex dimension exceeds three. |
| `non_finite_weight` | A filtration value is NaN or infinite. |
| `too_large` | An internal 32-bit count or memory allocation limit was exceeded. |
| `internal_error` | Defensive failure; indicates an implementation invariant was violated. |

Use `error_code_name(result.status)` for a stable textual spelling.  On
failure, `result.error` also reports the offending input indices and a message.

## Tests and benchmarks

The test suite checks:

- empty complexes, pure zero-dimensional inputs, tied weights, zero-length
  cancellation, cavities, and hollow boundaries;
- every validation/error path;
- randomized downward-closed complexes against an independent dense boundary
  reduction over `F_2`, `F_3`, `F_5`, `F_7`, and `F_11`.

Build the reproducible benchmark with:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DGSB_BUILD_BENCHMARKS=ON
cmake --build build -j
./build/persistent_homology_bench 105 3 2 1
```

The arguments are `vertices`, `maximum_dimension`, `prime`, and
`rips_mode(0/1)`.  On the development machine, a complete three-skeleton with
4,973,255 simplices and random Rips weights takes about 4-6 seconds with a peak
RSS of roughly 310-370 MB over the tested prime fields.  Reduced-column rows and
coefficients use compact 1-, 2-, 3-, or 4-byte storage according to the input
rank bound and field order, which keeps the odd-prime cases below the 384 MB
target.  Add a fifth benchmark argument `1` to run the included conventional
sparse boundary-matrix baseline on smaller instances.

## Complexity and memory behavior

Let `N` be the number of input simplices and `I` the number of
simplex-to-coface incidences (at most `4N`).  Filtration ordering is
`O(N log N)`; sparse reduction is output-sensitive in the filled entries of
the reduced coboundary columns.  The implementation stores one compact
incidence CSR, not three dense boundary matrices, and discards reduced columns
when the next dimension is reached.  With the requested input cap of five
million low-dimensional simplices, the benchmarked complete two- and
three-skeleta remain below the 384 MB memory target.
