# symra — exact sparse rational linear algebra

`symra` is a zero-dependency C++20 library for exact sparse rational linear
systems.  It computes, over `Q`:

- a reduced particular solution when `A x = b` is consistent,
- the exact rank and a complete kernel basis,
- a strict left-nullspace infeasibility certificate when `A x = b` is
  inconsistent,
- and every output fraction in canonical form (`gcd(num, den) = 1`,
  `den > 0`).

The solver is designed for large sparse symbolic/circuit/polytope systems
whose coefficients have very large coprime numerators and denominators.  It
never performs floating-point arithmetic.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The only requirements are CMake and a C++20 compiler.  No GMP, Boost, Eigen,
or other third-party library is used.

Targets:

- `symra` / `symra::symra`: static library
- `symra_solve`: command-line driver
- `symra_tests`: self-contained correctness suite
- `symra_bench`: sparse solver benchmark and dense-reference comparison

## Public API

```cpp
#include <symra/symra.hpp>

using namespace symra;

// Triplets are zero based; duplicate coordinates are combined.
std::vector<Triplet> entries = {
    {0, 0, Rational::parse("1/3")},
    {0, 1, Rational::parse("-2/7")},
    {1, 0, Rational::parse("5/11")},
};
SparseMatrix A(2, 2, entries);
SparseVector b(2, {{0, Rational::parse("4/5")}});

SolveResult result = solve(A, b);

if (result.consistent()) {
    // result.particular_solution: SparseVector
    // result.kernel_basis:        std::vector<SparseVector>
} else {
    // result.dual_certificate satisfies A^T y = 0 and b^T y = 1
}

// result.rank is exact for both statuses.
// result.pivot_columns / result.free_columns describe the certified RREF.
```

`SparseMatrix` and `SparseVector` validate all indices.  A zero denominator
throws `std::domain_error`; an index outside the declared dimensions throws
`std::out_of_range`; a right-hand-side length mismatch throws
`std::invalid_argument`.

`SolveOptions` exposes:

```cpp
SolveOptions options;
options.max_primes = 160;        // modular images per reconstruction attempt
options.initial_plans = 1;       // independent pivot plans sampled initially
options.verify = true;           // exact certificate verification (default)
options.plan_attempts = 8;       // pivot-plan retries
options.exact_fallback = true;   // small dense exact fallback
options.fallback_max_dimension = 512;
```

Exact verification is on by default.  Disabling it is intended only for
debugging or benchmarks; a successful, verified result is the only result the
library treats as certified.

## Input format for `symra_solve`

```text
rows cols
nnz
row col numerator/denominator      # nnz lines, 0 based by default
rhs_nnz
row numerator/denominator          # rhs_nnz lines
```

Use `--one-based` to switch to one-based indices, `--max-primes N` to change
the reconstruction cap, and `--no-verify` for diagnostics only.  Comments start
with `#`.

Example:

```text
2 2
4
0 0 1/3
0 1 -2/7
1 0 5/11
1 1 3/13
2
0 4/5
1 7/9
```

Output is machine readable:

```text
consistent 1
rank 2
rows 2
cols 2
x_nnz 2
0 ...
1 ...
kernel_dim 0
```

For an inconsistent system `consistent` is `0` and a `y_nnz` section follows
the kernel section.

## Algorithm

The implementation deliberately avoids exact rational Gaussian elimination on
the original huge fractions.  Such elimination can make intermediate
numerators and denominators grow far beyond the input size (nested determinant
denominators), causing the classic multi-hour/multi-gigabyte blow-up.

1. **Arbitrary precision layer.**  A signed base-2^32 integer with
   schoolbook multiplication and Knuth division, plus a canonical rational
   that reduces after every operation.  Inputs and outputs can have hundreds
   of digits.
2. **Sparse modular elimination.**  The matrix and right-hand side are reduced
   modulo a 61-bit prime.  Elimination is performed over `F_p` with:
   - dynamic column pivoting by minimum active column count,
   - row pivot selection by minimum row nonzeros (Markowitz-style cost),
   - sparse row merge updates,
   - packed bitset column bookkeeping for active-row membership.
   Disjoint union/free columns become kernel parameters.  Echelon rows are
   back-substituted for the particular solution and for each kernel vector.
3. **CRT and rational reconstruction.**  The same certified pivot plan is
   replayed modulo additional primes.  Residues are combined with Chinese
   remaindering and reconstructed by the extended Euclidean algorithm.  A
   prime that divides an input numerator/denominator, a pivot, or has a
   different consistency/rank profile is rejected and replaced.
4. **Exact certificate.**
   - consistent: verify `A x = b` and `A V = 0`;
   - inconsistent: verify `A^T y = 0`, `b^T y = 1`;
   - kernel independence follows from the reduced free-variable form, and
     the nonzero pivot minor modulo the seeding prime gives the rank lower
     bound.
   Verification uses one common denominator per sparse row/column instead of
   repeatedly adding reduced fractions, which keeps certificate checking fast
   for hundred-digit denominators.

If modular reconstruction cannot certify a result after the retry budget, a
small dense exact RREF is used as a safety net (up to
`fallback_max_dimension`); larger systems raise a diagnostic exception rather
than return an unverified answer.

## Measured performance

Environment: Apple clang 21, `-O3 -DNDEBUG`, single thread, arm64.  Matrices
are sparse banded systems with 9 off-diagonals per row.

| case | order | nnz | solution bits | time | peak RSS |
|---|---:|---:|---:|---:|---:|
| full rank | 5000 | 49,868 | 128 | 2.0 s | 64 MB |
| full rank | 5000 | 49,868 | 320 | 4.7 s | 76 MB |
| inconsistent (one zero row) | 5000 | 49,868 | 128 | 0.56 s | 79 MB |
| zero matrix, full kernel | 5000 | 0 | — | 1.4 s | 9 MB |

On a size where the dense exact reference is practical, the sparse modular
path is thousands of times faster under the same optimization:

```sh
./build/symra_bench --n 50 --bits 32 --naive 20
# naive dense exact: ~9.6 s
# sparse exact:      ~1.3 ms
# reported speedup:  ~7300x
```

The dense reference grows explosively with rational denominators; this is the
behavior the sparse modular design is intended to avoid.  The large-case runs
stay comfortably under the 256 MB working-memory target.

## Tests

The suite covers:

- BigInt division, decimal round-trip, large-multiplier multiplication, gcd;
- rational canonicalization, decimal/fraction parsing, zero-denominator errors;
- sparse index validation;
- full rank, high rank deficiency, all-zero rows/columns, zero matrices;
- underdetermined and overdetermined systems;
- huge coprime denominators;
- contradictory equations and strict dual certificates;
- randomized small systems compared against an independent dense exact RREF
  oracle, including rank, nullity, consistency, and exact residual checks.

```sh
./build/symra_tests
```
