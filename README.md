# Streaming discrete mutual-information statistics

Header-only C++20 module for streaming, weighted, sparse discrete mutual
information (MI) and conditional mutual information (CMI).  It is intended for
distributed feature-selection pipelines that count high-dimensional sparse
events and later merge partial statistics from arbitrary shard topologies.

The primary header is `include/streaming_mi.hpp`; `mi_stats.hpp`,
`discrete_mi.hpp`, `mutual_information.hpp`, `streaming_discrete_mi.hpp` and
`mi_engine.hpp` are forwarding headers.

## Public API

```cpp
#include "streaming_mi.hpp"

streaming_mi::MutualInformation<std::uint64_t, std::uint64_t, long double> mi;
mi.add(feature_value, label, weight);   // also update/observe/add_sample/add_event
mi.merge(other_shard);                  // also combine/merge_from/operator+=

const auto result = mi.result();        // also estimate()/get_result()
result.mutual_information;              // bits
result.entropy_x;
result.entropy_y;
result.conditional_entropy_x_given_y;
result.diagnostics;                     // deterministic boundary diagnostics
```

```cpp
streaming_mi::ConditionalMutualInformation<
    std::uint64_t, std::uint64_t, std::uint64_t, long double> cmi;
cmi.add(x, y, z, weight);
cmi.merge(other_shard);

const auto result = cmi.result();
result.conditional_mutual_information;  // bits
result.conditional_entropy_x_given_z;
result.conditional_entropy_y_given_z;
result.entropy_z;
```

Keys may be any copyable, strictly ordered type (`std::uint64_t`,
`std::string`, `std::pair`, `std::tuple`, `std::vector<std::uint64_t>`, ...).
Weights must be finite and non-negative; `add` throws `std::invalid_argument`
otherwise.  A zero weight is valid but is not inserted into the sparse state.
All information quantities use base-2 logarithms (bits); `*_nats()` helpers are
provided on MI results.

## Information-theoretic guarantees

- `0 <= I(X;Y) <= min(H(X), H(Y))` for MI.
- `0 <= I(X;Y|Z) <= min(H(X|Z), H(Y|Z))` for CMI.
- `I(X;Y) == I(Y;X)` and `I(X;Y|Z) == I(Y;X|Z)`; swapping the variable
  arguments performs the same floating-point operations on the same multiset
  of terms, so the result is bit-for-bit symmetric.
- If the weighted joint distribution factorizes exactly, MI is returned as
  exactly `0.0` (not merely a small positive or negative rounding residue).
  CMI uses the exact conditional factorization
  `w(x,y,z) * w(z) == w(x,z) * w(y,z)`.
- Multiplying every input weight by the same exactly representable positive
  scale is numerically neutral.  In particular, scaling by any power of two is
  bit-for-bit invariant because binary exponents are accumulated separately and
  cancel algebraically.  For general rounded floating-point scale factors the
  only remaining difference comes from the rounded input values themselves.
- A merged state is exactly equal to a single-pass state for every merge
  topology: weights are accumulated as exact arbitrary-precision binary
  rationals, not as order-dependent floating-point sums.
- Reported values are clamped to their mathematical bounds and every clamp is
  recorded in `boundary_diagnostics` (`lower_bound_clamped`,
  `upper_bound_clamped`, `unclamped_value`, `lower_clamp_amount`,
  `upper_clamp_amount`).

## Sparse-state and determinism design

- One node stores only a `std::map` of active, non-zero joint buckets (two
  variables for MI, three for CMI), plus the exact total weight and integer
  counters.  It never allocates a dense Cartesian product, marginal arrays, or
  per-sample history.
- Marginals are derived on demand during `result()`; their temporary size is
  linear in the active joint bucket count.
- Each bucket weight is an exact dyadic rational `digits * 2^exponent`, with a
  `std::vector<uint32_t>` significand.  Addition, merge and exact
  independence tests are associative and commutative.
- Query iteration is ordered by the key map.  Contributions are sorted and
  accumulated with a compensated sum, making results independent of insertion
  order, shard order and merge topology.

## Build and test

```sh
cmake -S . -B build -DCMAKE_CXX_STANDARD=20
cmake --build build
ctest --test-dir build --output-on-failure
```

The CMake interface target is `streaming_mi` (alias
`streaming_mi::streaming_mi`).

The test suite covers known MI/CMI values, non-negativity and entropy bounds,
bit-exact symmetry, exact binary weight scaling, exact single-pass versus
left-fold/tree/right-fold shard merges, conditional independence, extreme
dynamic-range weights, zero weights, and 20k-bucket sparse state.
