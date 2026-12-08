# SeqAlign C++17

A dependency-free C++17 library for exact global sequence alignment with a
custom substitution table and affine gap penalties. It is aimed at batch
comparison of discrete symbol sequences of length \(10^3\)–\(10^4\), such as
host/query sequences and encoded code-token streams.

The library provides:

- Exact Gotoh affine-gap global scores with signed `open` / `extend`
  contributions.
- Complete forward-order traceback with deterministic tie-breaking.
- A full int64 three-state reference implementation.
- A subquadratic checkpoint/recompute traceback engine with measured peak
  working memory far below a full int64 score matrix.
- Batch scoring and batch alignment with a standard-library thread pool.
- An optional ARM64 NEON anti-diagonal int16 fast path; portable checked
  int64 row DP is used for arbitrary/unsafe tables and non-ARM platforms.
- CMake targets, CTest correctness tests, and a GCUPS/memory benchmark.

## Gap convention

`GapParameters{open, extend}` stores signed score contributions. A maximal
gap run of length `k` contributes:

```text
open + (k - 1) * extend
```

For the common penalty convention where the first gap residue costs 5 and each
additional residue costs 1, use `GapParameters{-5, -1}` or
`GapParameters::fromPenalties(5, 1)`.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The portable core uses only the C++17 standard library. The optional NEON
path is selected by architecture and proved safe by bounded range checks.
Pass `-DSEQALIGN_NATIVE_ARCH=OFF` for a portable build without
`-march=native`.

CMake options:

- `SEQALIGN_BUILD_TESTS=ON` builds `seqalign_tests`.
- `SEQALIGN_BUILD_BENCHMARKS=ON` builds `seqalign_bench`.
- `SEQALIGN_NATIVE_ARCH=ON` adds `-march=native` for Clang/GCC.

In this sandbox the system `/usr/bin/ar` and `/usr/bin/ranlib` can be Xcode
selector shims. The root CMake automatically prefers
`/Library/Developer/CommandLineTools/usr/bin/ar` and `ranlib` when present.

## Example

```cpp
#include "seqalign/sequence_alignment.hpp"

using namespace seqalign;

int main() {
    ScoreTable table = ScoreTable::dna(/*match=*/2, /*mismatch=*/-1);
    GapParameters gap{-5, -1};

    std::vector<Symbol> a = encodeBytes("ACGTACGT");
    std::vector<Symbol> b = encodeBytes("ACGACGT");

    Alignment alignment = alignGlobal(a, b, table, AlignmentOptions{gap});

    for (const EditOperation& op : alignment.operations) {
        // op.kind is Pair, ConsumeA, or ConsumeB.
        // op.a_index / op.b_index are zero-based consumed positions.
        // op.contribution is the marginal DP score of the column.
    }

    std::vector<std::vector<Symbol>> batch_a{a, a};
    std::vector<std::vector<Symbol>> batch_b{b, b};
    std::vector<Score> scores =
        alignScoreBatch(batch_a, batch_b, table, gap, /*threads=*/8);
}
```

For arbitrary discrete symbols, use `std::vector<seqalign::Symbol>`
(`int32_t`) and construct a dense `ScoreTable(alphabet_size, values)` where
`values[a * alphabet_size + b]` is the substitution score.

## Deterministic ties

All engines use the same canonical policy:

- Final-state and diagonal-predecessor ties choose `Pair` first, then
  `ConsumeA` (vertical), then `ConsumeB` (horizontal).
- Inside a vertical gap state, continuing the existing gap (`extend`) wins
  over opening a new gap from a pair state.
- Inside a horizontal gap state, continuing the existing gap wins over
  opening from a pair state.

The checkpoint engine reconstructs parent choices with the same candidate
order as `alignGlobalFullMatrix`. The randomized CTest suite compares the
complete operation sequence, including indices and marginal contributions,
for many small cases and several checkpoint block heights.

## Memory-efficient traceback

`alignGlobal` does not retain the full \(O(nm)\) three-state matrix. It:

1. Makes one forward pass and stores boundary rows every
   \(B\approx\sqrt{8n}\) rows (clamped to the sequence length and a small
   minimum block).
2. Traces blocks from the final endpoint backward.
3. Recomputes one block at a time and stores compact per-state parent choices.
4. Carries the selected boundary state/column into the preceding block.

Peak working space is

```text
O((n / B) * m + B * m + n + m) = O(m * sqrt(max(n,m)))
```

which is strictly subquadratic. For a 4096×4096 test case the benchmark/test
reports:

```text
peak working bytes: 4,996,114
one int64 matrix:  134,283,272 bytes
reduction:         96.28%
```

The returned operation vector is included in the accounted peak. The full
reference API remains available as `alignGlobalFullMatrix` for validation.

## Performance benchmark

Run the batch score benchmark:

```sh
./build/seqalign_bench score 48 4096 8 7
```

Arguments are `[mode] [pairs] [length] [threads] [rounds]`; mode is `score`,
`trace`, or `all`. GCUPS is computed as
`pairs * length * length / elapsed_seconds / 1e9`, counting one DP cell per
symbol-pair position (the three affine states are part of the cell update).

A representative validated run in this ARM64 environment (Apple clang 21,
10 logical CPUs) produced a best round of:

```text
score benchmark: pairs=48 length=4096 threads=8 rounds=7
round=4 seconds=0.052142 GCUPS=15.445
BEST score throughput: 15.445 GCUPS
```

Runs on a shared host vary with load; using more rounds reports the best
stable round. Set `SEQALIGN_REQUIRE_GCUPS=1` to make the benchmark return a
non-zero status when the best result is below 15 GCUPS.

The trace mode also reports the memory reduction and validates that the
reconstructed operations sum to the exact score and consume every input
symbol exactly once:

```sh
./build/seqalign_bench trace 4096 4096 8 1
```

## Error handling and overflow

The API throws `seqalign::EmptySequenceError` for empty A or B sequences,
`seqalign::InvalidScoreError` for malformed tables or out-of-alphabet
symbols, and `seqalign::OverflowError` when a conservative int64 bound or
checked addition detects arithmetic overflow. The NEON int16 kernel is only
selected after proving that all DP values and sentinel transitions stay in
range; otherwise the checked int64 kernel is used.

## Layout

- `include/seqalign/sequence_alignment.hpp`: public API.
- `src/sequence_alignment.cpp`: DP, reference traceback, checkpoint engine,
  batch scheduling.
- `src/simd_diag.hpp`: optional NEON anti-diagonal fast paths.
- `tests/test_sequence_alignment.cpp`: CTest correctness and limits.
- `benchmarks/bench_sequence_alignment.cpp`: GCUPS and memory benchmarks.
