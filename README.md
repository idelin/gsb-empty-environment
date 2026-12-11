# GSB SVD

Header-only API, compiled C++20 numerical kernel, pure standard library.

`gsb::svd` and `gsb::svd_solve` compute the thin SVD of a dense row-major
`double` matrix:

```text
A = U * diag(s) * VT
U  : m by k, row-major
VT : k by n, row-major
k  = min(m, n)
```

The singular values are nonnegative and sorted in descending order. A
truncated minimum-norm least-squares solution is available in the same pass.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library target is `GSB::SVD` (`gsb_svd`). No third-party library is used.

## API

```cpp
#include <gsb/svd.hpp>

std::vector<double> a = /* m*n, row-major */;
gsb::SvdResult r = gsb::svd(std::move(a), m, n);

if (!r.ok()) {
    std::fprintf(stderr, "%s\n", gsb::status_message(r.status));
}

// r.singular_values[i] >= 0, descending
// r.u[row*k + i]  is U(row, i)
// r.vt[i*n + col] is VT(i, col)
```

With a right-hand side:

```cpp
std::vector<double> b = /* m*rhs, row-major */;
gsb::SvdResult r =
    gsb::svd_solve(std::move(a), m, n, std::move(b), rhs, cutoff);

// x: n by rhs, row-major
const std::vector<double>& x = r.solution;
```

The cutoff is an absolute singular-value threshold. A singular triplet is
retained when `sigma > max(cutoff, eps * sigma_max)`. This machine-precision
floor gives a deterministic numerical rank for rank-deficient inputs while
preserving legitimate values well above `eps * ||A||_2`. `r.rank` is the
retained count. The returned `singular_values` themselves are not truncated.

Passing `std::move(a)` is important for large matrices: the input buffer is
reused as the output `U`. An lvalue argument still works, but then the caller's
matrix and the function's input copy coexist.

## Error Codes

| Status | Meaning |
| --- | --- |
| `ok` | success |
| `invalid_dimensions` | zero dimension, size overflow, or matrix/RHS size mismatch |
| `non_finite_input` | NaN or infinity in the matrix or RHS |
| `invalid_threshold` | negative or non-finite threshold |
| `allocation_failed` | allocation failure |
| `did_not_converge` | QR iteration budget exhausted |

`SvdOptions::max_qr_iterations` controls the per-singular-value QR budget; the
default is 1000. `SvdOptions::threshold` is used by `svd_solve` when the
overload that takes a numeric cutoff is not selected.

## Numerical Method

1. The matrix is globally scaled to avoid overflow and underflow.
2. Householder transformations reduce it in-place to upper bidiagonal form.
   Left and right reflector vectors are retained in the lower and upper
   triangles; no extra full matrix is allocated.
3. The left and right orthogonal factors are generated from those reflectors.
4. An implicitly shifted QR iteration with deflation computes the bidiagonal
   singular triplets. Givens rotations are applied to `U` and `VT` in bounded
   batches to reduce memory traffic while preserving row-major output order.
5. Singular values are sorted and the truncated pseudoinverse is applied to
   all right-hand sides.

The implementation handles zero matrices, rank-deficient matrices, wide and
tall matrices (wide inputs are internally transposed and mapped back),
single-row/single-column inputs, clustered singular values, and matrices with
entries spanning many orders of magnitude.

## Memory

For an `n` by `n` matrix passed with `std::move`, the large allocations are the
input buffer, reused as `U` (`n^2` doubles), and `VT` (`n^2` doubles): about
256 MB at `n = 4000`, below the 384 MB limit. Only `O(n)` auxiliary vectors and
bounded QR rotation batches are used. Wide matrices use
`2*m*n + m^2` doubles during the internal transpose path.

## Validation

`tests/test_svd.cpp` checks reconstruction, two-sided orthogonality,
descending nonnegative singular values, rank deficiency, explicit spectra with
condition number `10^14`, clustered values separated by less than `10^-11`,
extreme aspect ratios, large/small scaling, thresholds, multiple right-hand
sides, and minimum-norm behavior.

The benchmark is built as `gsb_svd_benchmark`:

```sh
./build/gsb_svd_benchmark 1024
./build/gsb_svd_benchmark 4000
```

It reports elapsed time, approximate GFlop/s, rank, and reconstruction norm
error for sizes up to 512.
