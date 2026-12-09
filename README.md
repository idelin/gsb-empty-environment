# GSB sparse generalized eigensolver

Self-contained C++17 module for the smallest algebraic eigenpairs of the
sparse symmetric generalized problem

```text
K x = lambda M x
```

where `K` is finite and symmetric and `M` is finite, symmetric and positive
definite. The implementation targets 32-pair industrial vibration and neutron
diffusion models with repeated roots, tightly clustered eigenvalues, rigid
zero modes and large stiffness contrasts.

## Public API

```cpp
#include "gsb/generalized_eigensolver.hpp"

gsb::SparseMatrix K; // rows, cols, row_offsets, column_indices, values
gsb::SparseMatrix M; // CSR, row-major offsets and column indices

gsb::SolverOptions options;
options.requested_eigenpairs = 32;
options.residual_tolerance = 1.0e-12;

gsb::SolveResult result = gsb::solve_smallest_generalized(K, M, options);

// result.eigenvalues[j] is non-decreasing.
// result.eigenvectors has size n * k and is column-major:
//   eigenvectors[i + n * j] = component i of eigenvector j.
// Columns are normalized so that X^T M X = I.
```

`gsb::certify(K, M, eigenvalues, eigenvectors)` independently recomputes the
normalized generalized residuals and pairwise mass-orthogonality defects.

The function throws `gsb::SolverError` with one of these codes:

- `RequestedCountOutOfRange`: `k < 1` or `k > n`.
- `DimensionMismatch`: matrix dimensions or array layouts disagree.
- `NonFiniteInput`: NaN/infinity in matrix data or tolerances.
- `NonSymmetricMatrix`: missing or inconsistent transpose entries.
- `NonPositiveDefiniteMass`: symmetry/Cholesky or mass-Gram failure.
- `SolverConvergenceFailure`: the accuracy contract cannot be certified.
- `InvalidArgument` / `ResourceLimit`: malformed options or allocation limits.

## Implementation notes

- Input CSR is validated, sorted by column and duplicate entries are merged.
- Symmetry is checked with a scale-aware tolerance and a transpose lookup.
- Positive definiteness of `M` is checked explicitly. On Apple platforms the
  Accelerate sparse Cholesky backend is used; the portable path uses dense
  Cholesky for small matrices and the solver's mass-weighted Gram factorization
  as the large-matrix guard.
- Small problems (`n <= 1024`) use a dense generalized transformation, Cholesky
  factorization of `M` and LAPACK/Accelerate symmetric eigensolver.
- Large problems use a block, mass-orthonormal Rayleigh-Ritz solver with:
  - block expansion for repeated and clustered subspaces;
  - thick restart retaining the lowest Ritz subspace;
  - incremental Rayleigh matrices;
  - diagonal Jacobi correction and an optional Accelerate shift-invert
    Cholesky correction;
  - final mass-QR normalization and Rayleigh-Ritz polishing.
- Apple builds link Accelerate for optimized BLAS/LAPACK and sparse direct
  correction. Other platforms use the built-in C++ kernels and Jacobi fallback.

## Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The unit test covers diagonal repeated roots and `1e-8` clusters, a
non-identity mass matrix with a known spectral construction, a 1200-order
tridiagonal reference, 600 repeated rigid-zero blocks and all required input
error classes.

The large benchmark builds a 200000-order CSR matrix with about 2.84 million
nonzeros and runs 32 pairs:

```bash
./build/gsb_benchmark fem direct 32 24 200000
./build/gsb_benchmark graph iter 32 60 200000
```

Arguments are: `scenario`, `backend` (`direct` or `iter`), requested count,
maximum iterations and optional matrix dimension. The benchmark prints wall
time, internal solver time, certified residual/orthogonality metrics and peak
RSS.

## Accuracy contract

The returned result is accepted by the strict path only when every reported
normalized generalized residual and every pairwise mass-orthogonality defect is
below `1e-11`. The default internal target is `1e-12`, leaving margin for the
independent certification metric. Eigenvalues are returned in non-decreasing
order and the complete requested block is mass-orthonormalized at finalization.

## Layout

- `include/gsb/generalized_eigensolver.hpp`: public C++ API and result types.
- `src/solver.cpp`: validation routing and public entry points.
- `src/sparse.cpp`: CSR validation, canonicalization, symmetry and SpMV.
- `src/certify.cpp`: residual and mass-orthogonality certification.
- `src/dense.hpp`: BLAS/LAPACK wrappers and portable dense fallbacks.
- `src/dense_solver.cpp`: small dense generalized path.
- `src/sparse_solver.cpp`: large sparse block Rayleigh-Ritz solver.
- `src/apple_direct.hpp`: optional Accelerate sparse Cholesky adapter.
- `tests/test_eigensolver.cpp`: correctness and error-handling tests.
- `tests/benchmark_large.cpp`: large sparse performance/memory harness.
