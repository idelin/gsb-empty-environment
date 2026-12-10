# FM / DeepFM Fused Second-Order Operator

A dependency-free C++20 static operator library for CSR sparse FM/DeepFM
second-order feature crossing. It consumes CSR row pointers, feature indices,
per-entry weights and a row-major embedding table, then computes the fused
interaction output together with weight and embedding gradients without
materializing an expanded `[rows, entries, dim]` tensor.

## Mathematical Contract

For one CSR row `r`, let entry `a` have feature id `j_a` and weight `w_a`, and
let `E_j[d]` be embedding component `d`. The explicit pairwise FM term is

```text
P_r = sum_{a < b} w_a w_b * dot(E_{j_a}, E_{j_b})
```

The kernel uses the equivalent row identity

```text
S[d] = sum_a w_a E_{j_a}[d]
Q    = sum_a w_a^2 * sum_d E_{j_a}[d]^2
P_r  = 0.5 * (sum_d S[d]^2 - Q)
```

The default `RunOptions::pair_scale = 1.0` matches the explicit unordered-pair
baseline. Pass `pair_scale = 2.0` for the common unhalved identity form
`sum_d (S[d]^2 - Q[d])`.

For upstream gradient `g_r = dL / dP_r` and scale `alpha`, the backward
formulas are evaluated in the second CSR pass while `S[d]` remains in a small
row-local accumulator:

```text
dP/dE_{j_a}[d] = g_r * alpha * w_a * (S[d] - w_a E_{j_a}[d])
dP/dw_a        = g_r * alpha * sum_d E_{j_a}[d] * (S[d] - w_a E_{j_a}[d])
```

Duplicate feature indices are treated as separate CSR entries, so pairs between
duplicate entries and all repeated accumulations are preserved. Zero-weight
entries contribute zero to the current forward value and embedding gradient
factor, but their weight gradient is still computed from their interactions
with the other entries.

Gradient outputs are accumulated with `+=`; callers own and zero-initialize
`grad_weights` and `grad_embeddings` when starting a fresh backward pass.

## Build

The project uses only the C++ standard library and builds a static library:

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The build produces:

- `build/libfm_fused.a`: static operator library and stable C ABI.
- `build/fm_fused_tests`: correctness, edge-case, C ABI and numerical checks.
- `build/fm_bench`: single-process benchmark and naive pair baseline.

For AddressSanitizer plus UndefinedBehaviorSanitizer:

```sh
cmake -S . -B build-san -DCMAKE_BUILD_TYPE=RelWithDebInfo -DFM_FUSED_SANITIZE=ON
cmake --build build-san --target fm_fused_tests -j
ASAN_OPTIONS=abort_on_error=1 UBSAN_OPTIONS=halt_on_error=1 \
  build-san/fm_fused_tests
```

On macOS, LeakSanitizer is not available in this toolchain; do not set
`detect_leaks=1` for the Apple Clang ASan runtime.

## C++ API

```cpp
#include "fm_fused/fm_fused.hpp"

fm_fused::CsrInput<float, std::int32_t, std::int64_t> csr{
    num_rows, row_ptr.data(), indices.data(), weights.data()};
fm_fused::EmbeddingTable<float> table{
    vocab_size, dimension, /*stride=*/0, embeddings.data()};

fm_fused::RunOptions options;  // validation and finite-input checks enabled

fm_fused::Status status = fm_fused::ForwardBackward(
    csr, table, grad_output.data(),
    output.data(), grad_weights.data(), grad_embeddings.data(), options);

if (status != fm_fused::Status::Ok) {
  // fm_fused::StatusName(status) describes validation/range/finite failures.
}
```

The header also provides `fm_fused::Forward` and `fm_fused::Backward`.
Templates support `float`/`double`, `int32_t`/`int64_t` indices and offsets,
and arbitrary positive dimensions. The tested acceptance range is 16 through
256, including non-multiple vector widths such as 17, 31, 63, 127, 129 and
255. `EmbeddingTable::stride` may be zero for tightly packed rows or at least
`dimension` for padded/aligned tables.

The stable C ABI is declared in `include/fm_fused/fm_fused_c.h` and exposes
`fm_fused_f32_forward`, `fm_fused_f32_forward_backward`, and the `f64`
equivalents with `int32_t` feature indices and `int64_t` CSR offsets.

## Input Validation and Non-Finite Values

With `RunOptions::validate = true` (the default), the operator checks:

- non-null and consistently monotonic CSR offsets;
- `row_ptr[0] == 0` and nonnegative offset bounds;
- feature ids inside `[0, vocab_size)`;
- valid dimension/stride and table size;
- finite CSR weights and embedding components.

Invalid structural input returns `Status::InvalidArgument`; out-of-range ids
return `Status::IndexOutOfRange`; NaN/infinite values return
`Status::NonFiniteInput`. For trusted hot paths, set `validate = false`; the
kernel then performs ordinary IEEE-754 arithmetic and propagates non-finite
values without hidden control-flow exceptions.

## Memory and Traversal

- No `N x K x D` intermediate embedding tensor is allocated.
- The only per-call kernel scratch is one row accumulator of `D` `double`
  values, at most 2048 bytes for `D <= 256`.
- Each row is processed with one CSR/embedding accumulation pass for the
  forward identity and one CSR/embedding gradient pass. The row accumulator
  stays in cache/registers and the immediately reused embedding rows remain
  hot.
- The hot loops use contiguous dimension traversal, compiler vectorization,
  restrict-style aliasing hints and short-distance software prefetch for the
  next sparse row.

## Correctness

`tests/test_fm_fused.cpp` compares the fused forward output, weight gradients
and embedding gradients against an independent double-precision explicit
`a < b` pair reference. It covers:

- every dimension from 16 through 256 with small randomized CSRs;
- selected double-precision dimensions through 256;
- duplicate feature ids in one row;
- exact zero-weight entries;
- empty rows and all-empty CSRs;
- NaN/Inf weights and embeddings;
- invalid indices, offsets and strides;
- the C ABI for both `float` and `double`.

The float path uses double-precision row accumulation before storing
`float` outputs/gradients. The double path keeps double accumulation. The
sanitizer build runs the same suite under ASan and UBSan with no runtime
diagnostics.

## Benchmark

The benchmark includes a deliberately simple direct pair-loop forward/backward
baseline and the fused kernel on identical CSR/embedding data. A full
million-row, million-vocabulary run can be launched with:

```sh
build/fm_bench \
  --rows 1000000 --vocab 1000000 \
  --k-min 128 --k-max 256 \
  --dims 16,32,64,128,256 \
  --baseline-rows 32 --repeats 1
```

A smaller representative shape with 20,000 rows, 1,000,000 vocabulary ids and
exactly 256 entries per row was measured on the local arm64 macOS host with
one benchmark process:

| Dimension | Naive pair time (32 rows) | Fused subset time | Same-workload speedup |
|---:|---:|---:|---:|
| 16  | 0.014351 s | 0.000136 s | 105.55x |
| 64  | 0.120952 s | 0.000869 s | 139.15x |
| 256 | 0.667069 s | 0.005128 s | 130.08x |

The speedup is measured on the same first 32 CSR rows for both implementations.
The benchmark also reports full-batch fused time, entries/s,
`entries * dimension / second`, scratch bytes and peak RSS.

The full local acceptance-shaped run used 1,000,000 rows, 1,000,000 vocabulary
ids, 191,917,146 CSR entries (191.92 per row on average), and the default
unvalidated timed kernel path:

| Dimension | Naive pair time (32 rows) | Fused subset time | Speedup | Full fused fwd+bwd |
|---:|---:|---:|---:|---:|
| 16  | 0.013789 s | 0.000178 s | 77.27x  | 7.074 s   |
| 64  | 0.051778 s | 0.000242 s | 214.22x | 40.138 s  |
| 128 | 0.161414 s | 0.002854 s | 56.55x  | 82.943 s  |
| 256 | 0.274645 s | 0.003628 s | 75.70x  | 118.872 s |

These numbers were collected on a loaded arm64 macOS host with one benchmark
process and no third-party BLAS/OpenMP. The subset ratio compares the same 32
rows and both forward plus backward work; the full-batch column is the measured
single fused call after one warmup call. Peak RSS includes the benchmark-owned
CSR, embedding, output and gradient storage; the operator's own additional
scratch remains one `D`-double row accumulator (2 KiB at `D = 256`), well below
the 64 MiB workspace bound. Use `--validated` to include the library's finite and
range validation in the timed path; validation is negligible at million-row
scale but can dominate very small batches that touch only a tiny embedding subset.
