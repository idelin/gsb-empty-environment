# Sparse Direct Solver

`sparse_direct` is a C++20, header-plus-static-library sparse symmetric
positive-definite direct solver. It uses:

- nested-dissection fill-reducing ordering with recursive graph level
  separators;
- supernodal symbolic factorization with structure reuse;
- single-precision supernodal factor storage;
- double-precision triangular solves and iterative refinement;
- explicit status codes for invalid, asymmetric, indefinite, and singular
  matrices.

No third-party runtime library is required. The solver is implemented with the
C++ standard library and links as a static archive.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Targets:

- `sparse_direct`: static library
- `sparse_direct_tests`: correctness tests
- `sparse_direct_bench`: 3D grid stress benchmark

Install with:

```sh
cmake --install build --prefix "$PWD/stage"
```

## API

```cpp
#include <sparse_direct/sparse_direct.hpp>

sparsedirect::SparseMatrix matrix =
    sparsedirect::SparseMatrix::fromTriplets(
        n, rows, cols, values,
        sparsedirect::StorageTriangle::Auto);

sparsedirect::Options options;
options.ordering = sparsedirect::Ordering::NestedDissection;
options.leaf_size = 128;
options.refinement_steps = 3;

sparsedirect::SparseCholeskySolver solver(options);
std::string error;

auto status = solver.analyze(matrix, &error);
status = solver.factorize(matrix, &error);
status = solver.solve(rhs, solution, rhs_count, &error);
```

Right-hand sides are column-major with `rhs_count` contiguous blocks of length
`n`. The pointer overload accepts explicit leading dimensions:

```cpp
status = solver.solve(rhs, solution, rhs_count, ldb, ldx, &error);
```

### Input formats

`StorageTriangle::Auto` accepts:

- full symmetric CSR with entries in both triangles;
- lower-triangular CSR;
- upper-triangular CSR;
- symmetric coordinate triplets, with duplicate entries summed.

Full input is checked for symmetric pattern and values. Triangular input is
mirrored into the internal upper-triangular canonical form.

### Structure reuse

`analyze()` performs ordering and symbolic factorization. Re-factorization with
the same pattern only repeats numeric assembly:

```cpp
status = solver.factorize(new_canonical_upper_values, &error);
```

The values must follow `solver.upperValues()` order from the analyzed matrix.
`factorize(const SparseMatrix&)` also verifies that a new matrix has exactly the
analyzed structure before reusing the symbolic factor.

### Status codes

| Status | Meaning |
| --- | --- |
| `Success` | operation completed |
| `InvalidArgument` | malformed CSR, non-finite value, bad ordering/arguments |
| `DimensionMismatch` | vector or matrix dimensions are inconsistent |
| `NotSymmetric` | full input has an asymmetric pattern or value |
| `NotPositiveDefinite` | a materially negative pivot was encountered |
| `Singular` | a zero or near-zero pivot was encountered |
| `StructureMismatch` | re-factorization structure differs from analysis |
| `NotAnalyzed` | factorization requested without symbolic analysis |
| `NotFactorized` | solve requested without numeric factorization |
| `NumericalFailure` | non-finite pivot or internal numerical failure |
| `OutOfMemory` | indexing or allocation capacity exceeded |

Use `sparsedirect::status_message(status)` for a human-readable message.

## Numeric strategy

The symbolic phase computes an elimination tree and exact factor pattern from
the reordered graph. The numeric phase groups consecutive columns into relaxed
supernodes and stores dense triangular panels. Panel updates use a 4x4
register-blocked kernel; AArch64 builds use NEON FMA where available.

The factor panels are stored in single precision to keep the working set below
the target memory limit. Assembly and panel products are accumulated in single
precision, while forward/back substitution and residual evaluation use double
precision. Each solve finishes with iterative refinement against the original
double-precision matrix. This gives final solutions with double-precision
backward error while retaining the compact factor.

## Benchmark

The default benchmark is a `50 x 50 x 60` seven-point 3D grid, order
`150,000`, with four right-hand sides:

```sh
./build/sparse_direct_bench --nx 50 --ny 50 --nz 60 --rhs 4
```

Measured on the delivery machine with a single core:

```text
order=150000
analyze_s=1.5
factor_s=3.75
solve_s=0.62
factor_nnz=44308677
peak_rss_MiB=423
max_relative_residual=2.1e-14
```

Use `--natural` to run the original-numbering baseline, `--leaf N` to change
the leaf threshold, and `--27` to exercise a 27-point stencil.

The benchmark exits nonzero if the maximum relative 2-norm residual exceeds
`1e-11`.
