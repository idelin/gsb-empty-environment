# Zero-dependency C++20 NUFFT component

A header-only, single-threaded C++20 implementation of the three non-uniform
discrete Fourier transform operators for 1D, 2D and 3D double-precision data:

- Type 1: arbitrary non-uniform sample strengths -> regular integer frequency grid.
- Type 2: regular integer frequency spectrum -> arbitrary non-uniform target points.
- Type 3: arbitrary non-uniform source points/strengths -> arbitrary non-uniform
  target frequency points.

The component has no third-party dependencies, uses only the C++ standard library,
and is designed for repeated calls with changing coordinates and complex weights
after a plan has been constructed.

## Files

- `include/nufft/core.hpp`: status types, radix-2 FFT, Kaiser-Bessel gridding
  kernel, adjoint-paired type 1/2 core and `NufftPlan`.
- `include/nufft/type3.hpp`: adaptive type-3 scaling, intermediate regular grid,
  windowed-sinc reconstruction and `Type3Plan`.
- `include/nufft/nufft.hpp`: umbrella header.
- `tests/test_nufft.cpp`: direct `long double` reference, all dimensions/signs,
  adjoint conservation, edge cases and sanitizer coverage.
- `tests/alloc_check.cpp`: global `operator new` counting for steady-state calls.
- `bench/bench_nufft.cpp`: million-point benchmark harness.
- `examples/basic.cpp`: minimal embedding example.

## Numerical convention

Coordinates are angular coordinates in radians. For mode index `i_d` in
`[0, n_d)`, the integer mode is

```text
k_d = mode_first[d] + i_d
```

and the transform uses

```text
exp(i * sign * sum_d k_d * x_{j,d}),  sign = -1 or +1.
```

The default grid is centered: `mode_first[d] = -n_d / 2`, giving
`{-floor(n_d/2), ..., ceil(n_d/2)-1}`. Set `centered_modes = false` for the
standard `0 ... n_d-1` layout, or supply an explicit `mode_first`.

Coordinates are periodically reduced modulo `2*pi` before gridding, so very large
finite unwrapped coordinates and points near a period boundary are handled safely.
Coordinates use interleaved row-major layout:

```text
[x0, y0, z0, x1, y1, z1, ...]
```

The type-3 operator uses the direct kernel

```text
exp(i * sign * sum_d source_{j,d} * target_{l,d})
```

and automatically recenters/scales each axis, chooses a preallocated intermediate
integer grid from the observed target span, and reconstructs off-grid samples with
a compact Kaiser-windowed sinc kernel.

## Embedding

Copy the `include/nufft/` directory into the host include path and compile with
C++20. A minimal call is:

```cpp
#include "nufft/nufft.hpp"

nufft::PlanConfig config;
config.dim = 2;
config.modes = {1000, 1000, 1};
config.max_points = 1'000'000;
config.tolerance = 1.0e-13;

nufft::NufftPlan plan(config);
std::vector<double> coordinates(points * 2);
std::vector<std::complex<double>> values(points), spectrum(plan.mode_count());

nufft::Status status =
    plan.type1(coordinates, values, spectrum, nufft::Sign::Negative);

std::vector<std::complex<double>> targets(points);
status = plan.type2(coordinates, spectrum, targets, nufft::Sign::Positive);
```

Type 3 uses `nufft::Type3Plan` and `Type3Config`; all work arrays, FFT tables and
kernel tables are allocated in the constructor. The execute methods only use the
preallocated buffers and stack-sized stencil storage.

## Build and validation

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel 2
ctest --test-dir build --output-on-failure
./build/nufft_example
./build/nufft_alloc_check
./build/nufft_bench accept 3
```

The correctness suite compares every returned vector against a `long double`
direct summation reference for 1D/2D/3D, both exponent signs, random and highly
clustered/boundary distributions, zero inputs, a single mode and huge folded
coordinates. It also checks the conjugate-transpose inner-product identity between
the sign-paired type 1 and type 2 calls.

Observed local validation on Apple Clang 21/ARM64:

- `nufft_tests`: 890 checks, 0 failures.
- Default high-accuracy configuration (`core m=9`, type-3 `W=16`): all tested
  relative Euclidean errors are below `1e-12`; the largest error in the fixed
  890-check seed suite is about `1.3e-13` for the 3D type-3 boundary case, while
  type 1/2 remain around `3e-14` or better.
- Faster `NUFFT_TEST_CORE_M=8` configuration still passes all 890 checks, with
  maximum observed error about `7.4e-13`.
- Adjoint residual in the small deterministic suite is at machine-roundoff scale
  (typically `1e-17` to `1e-14` relative to the normalization used by the test).
- `nufft_alloc_check` reports `steady_state_heap_allocations=0` after warmup.
- A full `clang++ -fsanitize=address,undefined` run of `nufft_tests` passes.

The benchmark prints minimum, median and mean milliseconds for each operator.
For the strict speed target, the benchmark can use the smaller validated core
stencil:

```sh
NUFFT_BENCH_CORE_M=8 NUFFT_BENCH_T3_W=16 \
  ./build/nufft_bench accept 3
```

The default library parameters favor the `1e-13` requested precision with extra
margin; `halfwidth` and type-3 interpolation width can be reduced by the host when
its accuracy budget permits.

## Robustness contract

- Zero source/target counts produce correctly sized zero outputs.
- A one-mode grid evaluates the exact DC sum/constant spectrum path numerically.
- NaN/Inf coordinates or complex inputs return `Status::NonFiniteInput`.
- Counts above the configured capacities return `Status::CapacityExceeded`.
- Dimension and span-size mismatches return `Status::InvalidArgument`.
- The implementation is single-threaded and has no shared mutable state across
  plans; separate plans may be used independently by the host.
