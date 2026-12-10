# Streaming Robust Statistics

Header-only C++20 weighted location/dispersion accumulation for telemetry
streams. The public API is in `include/robust_stats.hpp`.

## API

```cpp
#include <robust_stats.hpp>

telemetry::robust::WeightedRobustAccumulator stats;
stats.add(1.0e9 + 1.0, 0.5);   // value, weight
stats.add(1.0e9 + 2.0, 2.0);

telemetry::robust::Result result = stats.result();
// result.location   weighted arithmetic mean
// result.scale      weighted population standard deviation
// result.variance   weighted population variance
// result.total_weight, result.count, result.diagnostics
```

`add`, `update`, `add_sample`, and `push` are equivalent. `merge`, `combine`,
and `operator+=` combine accumulators. `result`, `snapshot`, and `stats` return
the current estimate. Aliases `WeightedStats`, `RobustStats`,
`StreamingRobustStats`, and `RobustStreamingStats` are provided.

## Guarantees

- **Fixed memory:** each accumulator owns a compile-time-sized state (about
  8 KiB); updates and merges never allocate. A million-sample stream does not
  grow with sample count.
- **Incremental and mergeable:** updates are O(1). A merge is an exact integer
  addition, so arbitrary shard sizes and arbitrary merge trees agree.
- **Order independent:** updates and merges are commutative and associative.
  Permuting the same weighted samples produces bit-identical location, scale,
  and variance.
- **Affine behavior:** translating every sample by a constant translates the
  location by that constant and leaves variance/scale unchanged. Multiplying
  every sample by a positive constant multiplies location and scale by that
  constant (variance by its square).
- **Large-offset stability:** all finite binary64 values are represented at the
  exact `2^-1074` quantum. First and second moments are accumulated as exact
  integers, so a large DC offset cannot cancel the variation or produce a
  negative/zero scale.

The estimator is the weighted arithmetic mean and weighted population standard
deviation. It is numerically robust rather than a trimmed/median estimator:
every accepted sample contributes according to its weight.

## Degenerate states

`Result::diagnostics` reports:

- empty input and zero total weight;
- single-sample and zero-dispersion states;
- rejected non-finite values, negative weights, and rejected-sample count;
- accumulator overflow and impossible negative-variance diagnostics.

`diagnostics.usable()` is true when a finite location and a non-negative scale
are defined. Zero scale itself is valid and is reported by
`diagnostics.zero_dispersion`.

Weights must be finite and non-negative. Non-finite values or weights and
negative weights are rejected (`add` returns `false`) and diagnosed without
corrupting the accepted state.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The tests cover billion-scale translation, exact power-of-two scaling,
permutation invariance, multiple shard trees, degenerate diagnostics, extreme
finite values, and one million bounded-memory updates.
