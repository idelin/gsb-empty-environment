# kll — mergeable KLL quantile sketch for Go (standard library only)

`package kll` implements the Karnin–Lang–Lovett (KLL) streaming quantile
sketch for `float64` streams. It gives monotone `CDF` / `Rank` /
`Quantile(phi)` queries, exact `Count`/`Min`/`Max` bookkeeping, silent
`NaN` filtering, deterministic injectable compaction randomness, and
unbiased merging of sketches with different heights and sample counts.

Import path (this module is `prescreen.local/ps-7fb9487506`):

```go
import "prescreen.local/ps-7fb9487506/kll"
```

## Quick start

```go
sketch := kll.NewWithSeed(200, 2026) // k=200 is the classic KLL default
for _, x := range stream {
    sketch.Add(x) // NaN values are silently ignored
}

median := sketch.Quantile(0.50)
p95    := sketch.Quantile(0.95)
p99    := sketch.Quantile(0.99)
cdfAt  := sketch.CDF(123.4)   // normalized rank in [0,1], monotone
rankAt := sketch.Rank(123.4)  // estimated number of values <= 123.4
n      := sketch.Count()      // exact number of accepted observations
min, ok := sketch.Min()       // exact extrema
max, _  := sketch.Max()

// Distributed shards: merge any number of sketches, even with different
// heights/sample sizes (same k is recommended for a uniform guarantee).
root := kll.New(200)
root.Merge(shardA)
root.Merge(shardB)
```

`New(k)` uses a fixed deterministic RNG (hermetic tests/reproducible runs).
`NewWithSeed(k, seed)` and `NewWithRNG(k, rng)` inject the compaction coin
source; any type implementing `Intn(int) int` (including `*math/rand.Rand`
and a custom deterministic generator) is accepted.

## How the compactor hierarchy works

- Level 0 is the stream-entry compactor. Each level has a capacity from the
  KLL geometric schedule with decay factor `c = 2/3` and hard floor `2`:
  `CapacitySequence(200) == [200 134 89 60 40 27 18 12 8 6 4 3 2]`.
  The `k`-capacity core sits at the high-weight top of the decay region;
  the size-2 entry levels perform the random pairwise matches from the
  KLL paper. Capacities grow by `1/c` while items are promoted and plateau
  at `k` above the core.
- When a level is full it is sorted; the injected RNG draws one fair
  parity bit and the even- or odd-indexed subsequence is kept (in place),
  promoted to the next level with doubled represented weight
  (`level i` items carry weight `2^i`); the source level is emptied and
  the cascade continues upward.
- Queries merge all levels into a sorted weighted view and answer rank /
  quantile by cumulative weight. The view is cached and invalidated by
  `Add`/`Merge`.
- `Merge` pools same-index levels (their `2^i` weights have the same
  meaning across sketches) and re-runs the compaction cascade, which is
  the standard unbiased KLL union and supports irregular merge trees.

The orientation of the schedule matters for accuracy at million scale:
putting the large `k` buffers at the stream bottom and shrinking the top
all the way to the size-2 carry chain lets a few giant-weight top items
dominate the weighted view (observed KS > 0.4 at N=1e6, k=200). The
canonical orientation used here keeps a rich O(k) weighted sample in the
query view and reproduces the published KLL error constant
(`KS·√k ≈ 0.28`; k=200 gives ≈1.3% max CDF error at N=1e6).

## Validation

Run the test suite:

```sh
go test ./... -count=1 -v
```

Run the standalone million-scale / tree-merge / error-bound report:

```sh
go run ./cmd/kllcheck
```

Observed results (deterministic seeds, Go amd64):

| scenario | N | k | max KS (CDF) | P99 rank error | retained |
|---|---:|---:|---:|---:|---:|
| uniform stream | 1,000,000 | 200 | 0.0146 | 0.0063 | ~170 |
| skewed log-normal | 1,000,000 | 200 | 0.0139 | 0.0032 | ~171 |
| four-mode multimodal | 1,000,000 | 200 | 0.0123 | 0.0019 | ~157 |
| NaN-filtered (~5% NaN) | 1,000,000 | 200 | 0.0108 | — | ~391 |
| 16-shard binary merge tree | 1,000,000 | 200 | 0.0113 | 0.0063 | ~191 |
| unbalanced tree (incl. 1-item shard) | 949,454 | 128 | 0.0177 | — | ~182 |
| cross-k merge (64 + 256 → 128) | 300,000 | — | within bound | — | — |

The scaling test checks `max KS · √k < 1.5` for `k ∈ {32,64,128,200}`
(measured ≈ 0.22–0.29) and that every run stays under the conservative
theoretical envelope `RankErrorBound(k) = 2/√k`. All CDF/Rank/Quantile
sweeps are asserted monotone non-decreasing, and same-seed construction is
byte-for-byte reproducible.

Benchmarks (i7-1360P): `Add` ≈ 0.55 µs/op (~30 B/op, 1 alloc/op amortized),
cached `Quantile(0.99)` ≈ 10 ns/op.
