# High-performance non-negative CP tensor factorization

This directory delivers a self-contained C++17 module for deterministic,
strictly non-negative rank-`R` CANDECOMP/PARAFAC decomposition of dense
double-precision third-order tensors:

```text
X[i,j,k] ≈ Σ_{r=1}^{R} A[i,r] B[j,r] C[k,r]
```

The public header is `include/nn_cp/nn_cp.hpp`. The solver is serial and
deterministic for a fixed seed, input, compiler, and BLAS backend. On Apple
platforms it uses Accelerate's serial CBLAS kernels; a portable scalar GEMM
fallback is included for other platforms.

## Memory layout and API

The input tensor is C-order row-major:

```cpp
X[(i * dim1 + j) * dim2 + k]
```

Each factor matrix is also row-major with one component per column:

```cpp
A[i * rank + r]
B[j * rank + r]
C[k * rank + r]
```

Basic embedding:

```cpp
#include "nn_cp/nn_cp.hpp"

nncp::Options options;
options.rank = 32;
options.relative_tolerance = 1.0e-3;  // ||X - Xhat||_F / ||X||_F
options.max_iterations = 128;
options.seed = 20261210;

nncp::Result result =
    nncp::factorize_cp(tensor.data(), 512, 512, 128, options);

// result.factors.mode0 / mode1 / mode2 contain A / B / C.
// result.report.relative_error, iterations, converged and elapsed_ms.
double checked = nncp::relative_reconstruction_error(
    tensor.data(), 512, 512, 128, result.factors);
```

The CMake interface target is `nncp::nn_cp` (or `nn_cp`). On macOS it links
Accelerate automatically. The header can also be included directly in an
existing target; link `-framework Accelerate` on Apple platforms.

## Correctness and robustness contract

- Every returned factor is checked during iteration and after scaling; values
  are clamped to zero only for non-finite or negative coordinate updates.
  The public evaluator rejects negative or non-finite factors.
- Input validation scans every tensor element and throws
  `nncp::InputTensorError` for negative, NaN, or infinite values.
- Zero/negative dimensions, non-positive rank, unsupported thread counts, and
  invalid options throw `nncp::InvalidArgumentError` immediately.
- An all-zero tensor returns three zero factor matrices, relative error 0,
  `converged=true`, and `all_zero_tensor=true`.
- Ranks larger than one or more mode dimensions are supported; dead columns
  are skipped safely instead of producing NaNs.
- A fixed `seed` uses a fixed SplitMix64 stream. Full rank-32 runs in the
  benchmark are bitwise reproducible across repeated calls.
- The solver stops at `relative_tolerance`, at `max_iterations`, or after a
  configurable stagnation window. `Report` records which condition occurred.

The algorithm is cyclic HALS with multiple coordinate passes per mode and
cache-friendly blocked MTTKRP/GEMM kernels. Mode 0 uses one Khatri–Rao GEMM;
modes 1 and 2 use small slab GEMMs so the large tensor is streamed without
materializing a second full tensor or the full reconstruction.

## Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j4
ctest --test-dir build --output-on-failure
./build/nn_cp_example
```

The unit suite covers invalid inputs, all-zero tensors, all-zero slices,
bitwise reproducibility, rank exceeding mode dimensions, exact low-rank
recovery, and a noisy case compared with a high-iteration reference.

## Rank-32 performance probe

The CTest budget case is:

```bash
./build/nn_cp_perf \
  --scenario random --rank 32 --tol 0.05 \
  --max-iter 3 --inner-passes 4 --seed 20261210 \
  --strict-budget
```

`--strict-budget` fails if the end-to-end `factorize_cp` wall time exceeds
720 ms or peak RSS exceeds 450 MB. On the validation host (Apple Silicon,
Apple Clang 21, Release, Accelerate forced to one BLAS thread), a representative
run reported:

| Metric | Measured |
|---|---:|
| Tensor size | 512 × 512 × 128 = 33,554,432 doubles, 268.4 MB |
| Rank | 32 |
| End-to-end solver wall time | 290.2 ms |
| In-solver reported time | 233.1 ms |
| HALS sweeps | 2 |
| Verified relative error | 4.570e-2 for the 5% controlled stop |
| Peak RSS | 293.7 MB |
| Extra solver workspace | about 17.6 MB |
| Repeat-run factor comparison | bitwise identical, max diff 0 |

The same binary also completed full-scale degenerate probes within budget:

- All-zero K slices (`--scenario zero`): 314 ms, verified rel. 4.868e-2.
- Six-order component scale span (`--scenario scale`): 251 ms, rel. 2.905e-2.
- Highly collinear positive factors at the 5% probe: 165 ms, rel. 4.244e-2
  after one sweep.
- The stricter collinear command used by CTest
  (`--scenario collinear --tol 1e-2 --max-iter 8`) stopped after 3 sweeps with
  wall 472.2 ms, verified rel. 7.888e-3, and RSS 293.6 MB.
- Rank 64: 489 ms and 311.9 MB RSS at the same 5% probe.

Against the reported conventional runtime above 26 s, the 290 ms probe is
about 90× faster; the 720 ms acceptance limit itself corresponds to more than
36× relative to 26 s. Tighter tolerances naturally require more HALS sweeps;
the unit/reference tests demonstrate 1e-4-to-1e-7-level recovery on small
structured and noisy cases.

## Files

- `include/nn_cp/nn_cp.hpp` — embeddable header-only implementation and API.
- `tests/test_nn_cp.cpp` — dependency-free correctness and regression tests.
- `bench/nn_cp_perf.cpp` — full-scale generator, timing, RSS, verification,
  reproducibility, and budget assertions.
- `examples/basic_usage.cpp` — minimal host integration example.
- `CMakeLists.txt` — interface library, tests, benchmark, and example targets.
