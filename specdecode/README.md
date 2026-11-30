# specdecode

Zero-dependency Go package for tree-based speculative decoding verification
(SpecInfer / Leviathan style) and precise KV-cache compaction. Only the Go
standard library is used.

## Modules

- `tree.go` — draft tree topology validation, canonical depth-first
  flattening, the `K x K` ancestor causal attention mask, and RoPE position ids
  `prefixLen + depth(j)`.
- `dist.go` — probability helpers: normalization, argmax, temperature softmax
  (`T == 0` greedy, `T > 0` stochastic), categorical sampling, TVD and Pearson
  chi-square statistics, plus the injectable `RNG` interface.
- `verify.go` — strictly unbiased multi-branch tree rejection sampling. Each
  level applies `min(1, p_target/p_draft)` on residual masses, subtracts matched
  mass on rejection, and either advances to the next sibling or draws a residual
  bonus token when every sibling is rejected. Reaching a leaf draws one target
  bonus token so every round advances at least one token.
- `kv.go` — paged KV cache with block-pool reference counting, tree writes,
  overlap-safe compaction plans (topological scheduling with a scratch register
  that breaks cyclic moves), and rejected-branch / physical-block reclamation.

## Verification modes

- `Temperature == 0`: greedy exact match against standalone target decoding.
- `Temperature > 0`: stochastic rejection sampling; supply a seeded
  `*math/rand.Rand` (or any `RNG`) for deterministic replay.

## Tests

Run with:

```sh
go test ./specdecode/ -v
```

Coverage includes:

- statistical unbiasedness (150k trials each) with chi-square and TVD bounds
  showing the output converges to the target distribution;
- deterministic multi-branch residual-iteration scripts, including zero draft
  mass and full-rejection residual bonus paths;
- greedy exact match over hundreds of tokens with randomized trees;
- mask/topology/position-id validation and malformed-tree rejection;
- KV overlap-safe backward chains, cyclic permutations via scratch storage,
  randomized 300-case no-pollution fuzzing with block-reference conservation,
  and an end-to-end verify-then-compact round.
