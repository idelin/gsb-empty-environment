# GSB Exact Sparse Smith Algebra

A self-contained C++20 library for exact integer Smith normal form, integer
linear-system solving, and complete homogeneous lattice bases.  It uses only
the C++ standard library; there are no Boost, GMP, Eigen, or network
dependencies.

## Capabilities

- Arbitrary-precision signed integers with exact comparison, addition,
  subtraction, multiplication, truncated division/remainder, decimal I/O,
  gcd, and lcm.
- Sparse COO/triplet input with duplicate coordinates summed during loading.
- Exact Smith normal form with unique positive invariant factors
  `d_0 | d_1 | ... | d_(r-1)`.
- Correct handling of rank deficiency, zero rows/columns, negative entries,
  very large coefficients, and large common divisors.
- Optional dense unimodular transforms `U` and `V` such that
  `U A V = diag(d_0, ..., d_(r-1), 0, ...)`.
- Exact solvability test for `A x = b`, one integer particular solution, and
  a complete saturated integer basis of `ker_Z(A)`.
- Connected bipartite-component decomposition for sparse block/block-like
  matrices.  Independent block chains are merged by an exact gcd/lcm
  compare-exchange network, so the returned global sequence still satisfies
  successive divisibility.
- CMake build, CTest suites, a command-line tool, and a single-process
  benchmark.

The fast 10,000-order path does not materialize `U` or `V`.  Dense transform
matrices are optional and inherently require `O(m^2)` / `O(n^2)` integer
storage; request them only for small or medium matrices.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The CMake project uses C++20 and builds:

- `gsb_algebra`: static library.
- `gsb_smith`: command-line front end.
- `gsb_bench`: sparse-matrix benchmark.
- `test_bigint`, `test_smith`: CTest executables.

On the minimal macOS Command Line Tools environment used for validation,
CMake is pointed at `/Library/Developer/CommandLineTools/usr/bin/ar` when the
`/usr/bin/ar` Xcode shim is unavailable.

## C++ API

```cpp
#include "gsb/smith.hpp"

using namespace gsb;

TripletMatrix A(2, 3, {
    {0, 0, BigInt{2}},
    {0, 2, BigInt{-4}},
    {1, 1, BigInt{6}},
});

AlgebraOptions options;
options.computeKernelBasis = true;

SmithForm smith = computeSmithForm(A, options);
// smith.invariantFactors is positive and divisibility-ordered.

std::vector<BigInt> b = {BigInt{10}, BigInt{12}};
Solution solution = solveLinearSystem(A, b, options);

if (solution.solvable) {
    // solution.particular has length A.columns().
    // solution.kernelBasis.rows() == A.columns() - smith.rank.
    for (int row = 0; row < solution.kernelBasis.rows(); ++row) {
        // One complete integer kernel vector per row.
    }
}

// For small matrices, request and verify the unimodular factors:
AlgebraOptions transformOptions;
transformOptions.computeLeftTransform = true;
transformOptions.computeRightTransform = true;
transformOptions.componentDecomposition = false;
SmithForm withTransforms = computeSmithForm(A, transformOptions);
// withTransforms.leftTransform is U (m x m).
// withTransforms.rightTransform is V (n x n).
```

`analyzeMatrix` provides a convenience entry point that returns both Smith data
and an optional equation solution.

## Command-line format

Matrix files are whitespace-separated:

```text
rows columns number_of_triplets
row column value
...
```

Coordinates are zero-based.  Values may be signed arbitrary-precision decimal
integers.  The RHS file contains `rows` whitespace-separated integers.

```sh
./build/gsb_smith smith matrix.txt --json
./build/gsb_smith smith matrix.txt --u --v
./build/gsb_smith solve matrix.txt rhs.txt
./build/gsb_smith solve matrix.txt rhs.txt --json
```

A successful consistent solve exits with status `0`; an inconsistent system
prints `solvable=false` and exits with status `1`.  Usage/input errors exit
with status `2`.

## Benchmark

```sh
./build/gsb_bench \
  --kind blocks \
  --mode solve \
  --n 10000 \
  --block 16 \
  --degree 3 \
  --seed 7
```

Representative validation output from the canonical `build/` directory in this
shared, heavily loaded container was:

```text
BENCH_RESULT kind=blocks mode=smith n=10000 nnz=40000
  elapsed_ms≈3326 cpu_ms≈1036 max_rss_mib≈41 rank=9997 verified=1

BENCH_RESULT kind=blocks mode=solve n=10000 nnz=40000
  elapsed_ms≈3752 cpu_ms≈1090 max_rss_mib≈44 kernel_rows=3
  solvable=1 verified=1
```

Wall time varies because the validation host was running many unrelated
processes; the single-process CPU time is the stable cost.  The benchmark
generates a known integer particular solution for `solve` and checks
`A x = b` with the returned solution.  The process is single-threaded and uses
no parallel algebra.  An internal A/B on a 512-order block-degenerate matrix
showed the component path completing in about `24 ms` CPU while the same
engine with component decomposition disabled did not finish within `60 s`.

Other generators are `--kind chain` (sparse bidiagonal/chain matrices) and
`--kind random` (global random sparse matrices).  Dense random blocks larger
than the component fast-path sweet spot can still require substantial exact
Smith work because intermediate integer coefficients may grow; the component
path is specifically designed for sparse block and asymmetric block
degeneracy described in the task.

## Correctness validation

`tests/test_smith.cpp` includes:

- Fixed diagonal, rank-deficient, zero-row/column, negative, and large
  coefficient cases.
- 120 deterministic randomized small matrices compared with an independent
  reference based on all `k x k` minors and determinantal divisors.
- Exact checks that `U A V` equals the returned Smith diagonal and that
  `det(U), det(V) = ±1`.
- Exact residual checks for generated and arbitrary RHS vectors.
- Verification that every returned kernel row satisfies `A k = 0`.
- Saturated-basis checks: the gcd of all maximal minors of the kernel matrix is
  `1`.

`tests/test_bigint.cpp` covers signed truncating division, multi-limb Knuth
division reconstruction, decimal round trips, gcd/lcm, and mixed-sign
accumulation.  The suite also passes under AddressSanitizer and
UndefinedBehaviorSanitizer.
