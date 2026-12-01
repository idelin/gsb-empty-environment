# tspec — Tree-based Speculative Decoding (C++17, header-only)

A zero-dependency C++17 library that implements the two building blocks of
tree-based speculative decoding (Medusa / SpecInfer style):

1. **Topological flattening** of an arbitrary draft-token tree into an exact
   tree-causal attention mask and position-code offset array.
2. **Unbiased multi-branch rejection sampling** that reproduces the target
   model distribution `p` exactly, with log-space / `double` arithmetic that
   is robust to underflow, overflow and NaN, plus an injectable, reproducible
   PRNG.

## Build and test

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library compiles cleanly with the required strict flag set:

```bash
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror -Iinclude -Itests tests/*.cpp
```

There are no external dependencies; the only standard library headers used
are `<cmath>`, `<vector>`, `<random>`-free RNG code, and similar freestanding
facilities. A runnable demo lives in `examples/demo.cpp`.

## Library layout

| Header | Responsibility |
| --- | --- |
| `include/tspec/rng.hpp` | `SplitMix64Rng` deterministic PRNG and a `StdEngineRng` adapter |
| `include/tspec/numerics.hpp` | log-sum-exp, normalization, categorical sampling, residual, acceptance test |
| `include/tspec/tree.hpp` | `Node`, `FlatTree`, topological flatten and tree-causal mask |
| `include/tspec/rejection.hpp` | `verifyTree` / `verifyChain` unbiased rejection sampler |
| `include/tspec/tspec.hpp` | Convenience umbrella header |

## Data model

Each `Node` carries:

- `token_id` — proposed draft token,
- `parent` — parent node index (`-1` for the unique root),
- `q` — draft conditional distribution over the vocabulary for that branch,
- `p` — target conditional distribution from the parallel target forward pass.

`flattenTree(nodes)` returns a `FlatTree` with:

- `order` — a pre-order topological ordering (parents first, child order kept),
- `position` — depth of each flat node, used directly as position-code offset,
- `parent_in_order` — parent index in flat space,
- `causal_mask` — row-major `N x N` mask where query `i` attends exactly to
  itself and its ancestor chain, nothing else.

## Rejection sampling protocol

For every root-to-leaf path, each candidate token `x` is tested with

```
accept  iff  U < min(1, p(x) / q(x)),        U ~ Uniform(0, 1)
```

- On rejection, a correction token is drawn from the normalized residual
  `norm(max(0, p - q))` and the branch terminates.
- If the whole leaf path is accepted, one **bonus token** is sampled from the
  leaf node's target distribution `p`.

Each returned leaf-path marginal is distributed exactly as target-model
autoregression. The classic single-proposal speculative-decoding identity
guarantees this:

```
q(x) * min(1, p(x)/q(x)) + norm(max(0, p-q))(x) * sum_y max(0, p(y)-q(y))
  = min(q(x), p(x)) + max(0, p(x)-q(x))
  = p(x)
```

### Important usage note

For the output marginal to equal `p`, the draft candidates must themselves be
sampled from `q` (the normal speculative-decoding protocol). Feeding a fixed
candidate token tests the *conditional* distribution given that proposal, not
the marginal. The test suite in `tests/test_unbiased.cpp` builds trees by
drawing every candidate token from the draft law, mirroring real inference.

## Numerical safety

- All acceptance and residual math is performed in log-space.
- `logSumExp` prevents overflow/underflow even for log-probabilities around
  `-700` (verified by tests at the `1e-300` probability scale).
- Boundary probabilities are handled explicitly: `q=0 ⇒ reject`,
  `p=0 ⇒ reject`, `p>=q ⇒ accept`, `p=q=0 ⇒ reject`.
- A strictly-positive uniform draw (`uniformPositive`) guarantees that an
  acceptance probability of exactly 1 always succeeds.
- NaN log-probabilities throw `std::domain_error` instead of silently
  propagating.

## PRNG injection

Any type exposing `uniform01()` and `uniformPositive()` works as an RNG.
`SplitMix64Rng(seed)` is deterministic and reproducible; `StdEngineRng` wraps
standard engines such as `std::mt19937`.
