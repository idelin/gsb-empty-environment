# sparse_presolve

Zero-dependency C++20 presolve library for large sparse linear programs.
It accepts a CSR sparse LP, removes structurally and numerically redundant
parts, returns an equivalent reduced LP, reports certified infeasible/unbounded
status, and maps a reduced solution back to the original variable space.

Typical target: 100k rows, 300k columns, 3M nonzeros.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
./build/sparse_presolve_benchmark
```

Requirements: a C++20 compiler and CMake 3.16 or newer. There are no runtime or
third-party dependencies.

## API

```cpp
#include "sparse_presolve/presolve.hpp"

using namespace sparse_presolve;

Model model;
model.A = Matrix::from_triplets(m, n, row, col, value);
model.row_lower = ...;       // use -sparse_presolve::kInf / kInf
model.row_upper = ...;
model.col_lower = ...;
model.col_upper = ...;
model.objective = ...;
model.minimize = true;

Result result = presolve(model);
if (result.status == Status::Reduced) {
    Model& reduced = result.reduced;
    // Solve reduced with the optimizer of your choice.
    std::vector<double> reduced_x = ...;

    PostsolveResult original = result.postsolve(reduced_x);
    // original.x is in original column order.
    // original.objective, original.max_absolute_row_violation, ...
}
```

The reduced objective uses the same sense as the original:

```text
original objective = reduced.objective^T x + reduced.objective_offset
```

`Result::row_map` and `Result::col_map` map reduced positions to original
positions. `PostsolveResult` also checks the reconstructed vector directly
against the original model.

### Status contract

- `Status::Reduced`: a reduced model that the external optimizer should solve.
- `Status::Optimal`: presolve proved the whole model, usually because every
  variable was eliminated; `objective_offset` is the optimum.
- `Status::Infeasible`: a certificate was found (empty contradictory row,
  incompatible bounds, activity contradiction, or singleton conflict).
- `Status::Unbounded`: an improving ray in an unconstrained column was found and
  all remaining constraints were eliminated/certified feasible.
- `Status::InvalidInput`: malformed dimensions, indices, or non-finite data.

`Infeasible` and `Unbounded` are never guessed. If a model cannot be certified
during presolve, `Status::Reduced` is returned and the optimizer finishes the
decision. This avoids false status reports on coupled models.

## Reductions

- Exact power-of-two row scaling for coefficients across very large dynamic
  ranges.
- Double-double activity accumulation to reduce cancellation error.
- Fixed-column substitution.
- Empty-column elimination with objective-offset accounting.
- Singleton-row interval propagation and bound tightening.
- Activity-based bound tightening and contradictory-row detection.
- Redundant-row removal from variable bounds.
- Proportional-row contradiction detection across row scalings.
- Bounded sparse elimination certification for coupled equality systems.
- No-fill free-column elimination when a free variable occurs in exactly one
  equality row. The eliminated equation is replayed during postsolve.
- Empty-row removal and empty-matrix optimality detection.
- Improving-ray certification using a feasible base point, including coupled
  one-sided constraints.

All elimination records are kept in a postsolve plan. Fixed values, selected
empty-column values, tightened bounds, and free-variable back-substitutions are
therefore available after the presolver object has been destroyed.

## MPS and CLI

The library also includes a free-format MPS reader/writer:

```cpp
#include "sparse_presolve/mps.hpp"
MpsReadResult read = read_mps_file("model.mps");
Result result = presolve(read.model);
```

Command line:

```sh
sparse_presolve_cli model.mps -o reduced.mps
sparse_presolve_cli reduced.mps --solution reduced_x.txt --x-out original_x.txt
```

The CLI prints dimensions, reduction counts, status and objective offset. A
reduced solution is checked against the original model before exiting.

## Numerical and scale behavior

- Column indices use 32-bit unsigned integers; up to 4,294,967,295 rows,
  columns, and nonzeros are addressable by the index type.
- Infinite row and column bounds are represented by `+/- kInf`.
- Near-zero residuals after fixed substitution are treated as double-precision
  roundoff relative to the row magnitude.
- Reduction decisions use a conservative tolerance plus a machine-roundoff
  band. Raw absolute and relative row residuals are always returned by
  postsolve; the default acceptance check is the requested `1e-9`.

## Verification

`tests/test_presolve.cpp` contains:

- fixed, free, empty, singleton, maximization, unbounded and infeasibility
  cases;
- coefficients spanning `1e-6` to `1e12` and rows near `1e24`;
- 250 random LPs cross-checked against an independent vertex-enumeration
  reference, including reduced optimum, postsolve feasibility and objective;
- MPS round-trip structural tests.

`bench/benchmark.cpp` builds the target 100k x 300k x 3M model and compares
against a synchronous full-matrix multi-round scanner. A representative
Apple arm64 Release run:

```text
status=optimal output_rows=0 output_cols=0 output_nnz=0
baseline_seconds=3.035682 passes=512 converged=no
presolve_seconds=0.060435
speedup=50.23x peak_rss_mb=320.0
```

Build with `-DCMAKE_BUILD_TYPE=Release` for the benchmark comparison.
