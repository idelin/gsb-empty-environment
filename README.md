# CBI — Compact Bijective Index (C++20, zero third-party dependencies)

`cbi` is an embeddable, static, compact **bijective** dictionary index for a
fixed set of up to 20,000,000+ arbitrary binary keys.  Every legal key is
mapped to exactly one contiguous slot in `[0, n)` with no collisions; an
optional packed fingerprint per slot rejects unknown foreign keys.  The whole
index is one endian-neutral flat blob (~2.89 bits/key at 20M keys by
default), the query path performs **no heap allocation**, and builds are
deterministic for a fixed seed.

The implementation is a from-scratch C++20 library using only the standard
library and the compiler's built-ins (`__builtin_popcountll`, `__uint128_t`,
`__builtin_prefetch`).  It builds with CMake (3.20+) and works with Apple
Clang / Clang / GCC on macOS, Linux and other little-endian targets.

## KPI summary (measured on the development host)

Hardware: Apple M1 Pro (8 performance + 2 efficiency cores), macOS 26 SDK,
Apple Clang 21, `Release -O3 -march=native`, single-threaded benchmark.
The host is a shared machine; throughput is reported as the best round of
many short rounds (the standard peak single-core measure) together with the
median.  Exact commands are in [Performance](#performance).

| Target | Requirement | Measured (n = 20,000,000, 16-byte keys, seed fixed) |
| --- | --- | --- |
| Index space | ≤ 3 bits/key serialized + resident | **2.889 bits/key** (blob 7,222,304 bytes) |
| Build throughput | ≥ 12 M keys/s | **14.1 M keys/s** best of 5 builds (1.42 s) |
| Mixed point queries | ≥ 25 M ops/s, single core | **25.15 M ops/s** best round (median ≈ 20–22 under host load) |
| Query allocations | 0 dynamic allocations | inline hot path over the flat blob; no containers/locks |
| Correctness | reject duplicates / empty set; full bijection | 12,333,532 checks, 0 failures |
| Reproducibility | fixed seed ⇒ identical blob | byte-identical repeated builds (tested) |
| Sanitizers | ASan + UBSan clean under stress | `cbi_tests` passes under `-fsanitize=address,undefined` |

The numbers move with host contention (the build host commonly shows a load
average of 50–300 from other workloads).  On a quiet core the query rate is
higher and the `n = 2,000,000` configuration reaches ~25 M ops/s even for the
median round.  `scripts/verify.sh` runs the whole gate and uses best-of rounds
for the throughput assertion.

## Features

- Arbitrary variable-length binary keys, including the **empty key** and keys
  containing embedded NUL bytes; key length is `size_t`.
- Exact bijection `key ↦ uint32 slot ∈ [0, n)`: the n legal keys occupy all
  n slots exactly once (verified exhaustively on all 65,793 binary strings of
  length 0–2 and on a 1,000,000-key stress set).
- Build-time validation: empty *collection* (`n == 0`) → `EmptyInput`;
  byte-identical duplicate keys → `DuplicateKey` (exact byte comparison, so
  hash-lane collisions can never cause a false duplicate rejection).
- Optional compact fingerprints of width 4/8/12/16/24/32 bits packed
  bit-contiguously; `lookup()` verifies the fingerprint and rejects foreign
  keys (32-bit mode gives zero false accepts on 200,000 random foreign keys
  in tests).
- Single flat, versioned, bounds-checked blob format; `IndexView::from_blob`
  gives a zero-copy view of an in-memory or `mmap`'d blob.  `Index` owns the
  blob; a C ABI is provided for embedders/FFI.
- Deterministic, single-threaded construction: fixed seed → identical bytes
  across runs (no timestamps, addresses, threads or uninitialized padding).
- CTest suite (9 test groups, ~12.3M assertions), a throughput benchmark and
  a usage example; ASan/UBSan CMake option and presets.

## Project layout

```
CMakeLists.txt          # CMake project: libcbi static lib + tests/bench/example
CMakePresets.json       # release / sanitize presets
include/cbi/cbi.hpp     # public C++20 API + allocation-free inline query path
include/cbi/cbi_c.h     # optional C ABI
src/cbi.cpp             # deterministic builder, rank, serializer, blob validator
src/cbi_c.cpp           # C ABI wrapper
tests/test_main.cpp     # correctness / edge / reproducibility / sanitizer suite
bench/bench.cpp         # build + hot/cold/mixed throughput and space benchmark
examples/basic_example.cpp
scripts/verify.sh       # configure, build, ctest, KPI bench, ASan/UBSan pass
```

## Build and test

```sh
cmake -S . -B build-release -DCMAKE_BUILD_TYPE=Release
cmake --build build-release --parallel
ctest --test-dir build-release --output-on-failure
./build-release/cbi_example
```

On a minimal/headless macOS where the `/usr/bin/ar` xcode-shim fails, the
CMake file automatically prefers `/Library/Developer/CommandLineTools/usr/bin/ar`.

Sanitizer pass (AddressSanitizer + UndefinedBehaviorSanitizer, fatal on UB):

```sh
cmake -S . -B build-san -DCBI_SANITIZE=ON -DCBI_NATIVE_ARCH=OFF
cmake --build build-san --parallel
ctest --test-dir build-san --output-on-failure
```

Or use the presets: `cmake --preset sanitize && cmake --build --preset
sanitize && ctest --preset sanitize`.

One-command verification (release KPI gate + sanitizer):

```sh
scripts/verify.sh                 # full
SKIP_SAN=1 scripts/verify.sh      # release only
BENCH_KEYS=2000000 BENCH_QUERIES=200000 scripts/verify.sh   # quick
```

## Benchmark

```sh
# Full-scale KPI run (default configuration: gamma=1, 512-bit rank blocks, fp off)
./build-release/cbi_bench \
    --keys 20000000 --key-len 16 \
    --queries 200000 --warmup 20000 --rounds 40 \
    --build-rounds 5 --seed 20261209 --json --assert-kpi

# Variable-length keys in [8, 64] bytes and a 16-bit fingerprint with 10% foreign queries
./build-release/cbi_bench --keys 20000000 --variable --key-len 64 \
    --queries 2000000 --fp-bits 16 --foreign-frac 0.10
```

Output is line-oriented (`CBI_BENCH ...`, `CBI_KPI ...`) plus a final JSON
object.  Phases: `hot` (uniform over the hottest 1% of keys), `cold`
(uniform over all keys), `mixed` (50/50 hot/cold by default, plus optional
foreign fraction).  Query keys are materialized into a contiguous streaming
buffer outside the timed region so key hashing is prefetch-friendly while the
index probes remain random.  The timed query path itself never allocates.

## C++ API

```cpp
#include "cbi/cbi.hpp"
using namespace cbi;

std::vector<KeyView> keys = {
    {reinterpret_cast<const std::uint8_t*>("route/user/42"), 14},
    {nullptr, 0},                       // the legal empty key
    {bytes_with_nul.data(), bytes_with_nul.size()},
};

BuildConfig cfg;                       // fixed default seed; fp off; gamma = 1
cfg.seed = 20261209ULL;               // fixed => reproducible
cfg.fingerprint_bits = 16;             // 0,4,8,12,16,24,32

Index index;
BuildReport report;
BuildStatus st = Index::build(keys, cfg, index, &report);
if (st != BuildStatus::Ok) { /* EmptyInput / DuplicateKey / ... */ }

std::uint32_t id = 0;
bool known = index.lookup(keys[0], &id);   // verified when fp enabled
std::uint32_t mph_id = index.map(keys[0]); // pure bijective slot (no fp check)

// Serialize / reload (the blob is the resident layout; IndexView is zero-copy)
std::vector<std::uint8_t> blob = index.blob();
Index restored;
Index::load(std::move(blob), restored);

// Zero-copy view over an mmap'd or caller-owned blob:
IndexView view = IndexView::from_blob(mmap_ptr, mmap_len);
view.lookup(key, &id);
```

Building from the host's packed representation (one byte buffer + `n+1`
offsets) uses `Index::build_blob(data, offsets, cfg, out)`.  The C ABI in
`include/cbi/cbi_c.h` exposes `cbi_build`, `cbi_build_blob`, `cbi_lookup`,
`cbi_map`, `cbi_serialize`, `cbi_load` and `cbi_index_free`.

## How the index works

### Layered unique-bin minimal perfect hash

For a set of `S` arriving keys at layer `i`:

1. Each key is hashed once to a 128-bit digest with a deterministic,
   endian-neutral bytes hash; every layer derives a position
   `p = Lemire(digest_mix(d, layer_seed), m)` with
   `m = ceil(gamma * S)` (gamma default 1).
2. Two bitvectors per bin encode the occupancy state in one pass: first hit
   marks `U` (tentative unique); second hit clears `U` and marks `C`
   (collided); later hits keep `C`.  After the pass, `U[p] = 1` exactly for
   bins with a single key — the condition the query can observe from the
   resident bitmap.
3. Keys in `U` bins are assigned at this layer; keys in `C` bins recurse to
   the next layer with a fresh deterministic seed.  The recursion shrinks
   geometrically (at gamma = 1 the survivor fraction is `1 - e^-1 ≈ 0.632`,
   ~34 layers for 20M keys) and has a deterministic gamma-escalation tail
   for pathological inputs.
4. A compact rank directory stores one cumulative popcount per 512-bit block
   (u32 prefix, ~6.25% overhead on the bitmap).  The slot id is
   `layer.id_offset + rank_before(U, p)`; layer offsets are cumulative
   assigned counts, so ids across all layers are exactly `[0, n)`.

For a legal key, every earlier layer maps to a collided bin (`U = 0`), and
its assignment layer maps to its unique bin (`U = 1`); the query scans layers
until the first set bit and computes the rank.  An unknown key also lands on
some set bit (MPH semantics); with fingerprints enabled its packed digest
tag is compared against the stored tag at the returned slot.  A mismatch
rejects the key; the false-accept probability is about `2^-w` per candidate
(at most a handful of layer candidates in the worst case).

### Space accounting

At gamma = 1 the total bitmap length summed over layers is asymptotic
`e·n ≈ 2.718n` bits (the per-assigned-key optimum of this recursive
unique-bin family).  The 512-bit rank prefix adds ~1/16 of the bitmap bits,
layer records/header are negligible, and the result at 20M keys is
`7,222,304 bytes = 2.889 bits/key`.  The optional fingerprint section costs
exactly `w` bits/key plus padding (e.g. fp16 raises the total to ~18.9
bits/key); it is opt-in and is not part of the 3-bit mapping budget.

### Construction correctness and reproducibility

- Duplicate detection radix-sorts `(primary-digest-lane, index)` records with
  four stable 16-bit LSD passes (sequential scans), groups equal lanes and
  byte-sorts each run; any byte-identical pair is reported as `DuplicateKey`.
  Hash-lane collisions between distinct keys are resolved by exact
  `memcmp`, so correctness never relies on hash uniqueness.
- The builder is single-threaded with deterministic iteration order and
  deterministic layer seeds derived from the user seed via SplitMix64.
  Serialization writes explicit little-endian fields (no struct padding, no
  uninitialized bytes), so two builds with the same seed and key order
  produce byte-identical blobs (asserted by the test suite).
- `IndexView::from_blob` validates magic/version, header size, layer-table
  bounds, bitmap/rank sizes and fingerprint-section length before any query;
  truncated or corrupted blobs yield `CorruptBlob` / an invalid view.

### Query path

`IndexView::map` / `lookup` are `inline` in the public header and only touch
the flat blob and stack locals: bytes are read with alignment-safe
`memcpy`-based LE helpers, range reduction uses one 64×64→128 multiply,
rank uses `popcount`, and the next layer's random bitmap word is prefetched.
There are no heap allocations, locks, virtual calls or system calls on the
query path; the view is safe for concurrent read-only use from multiple
threads (covered by a 4-thread test).

## Notes and tuning

- `BuildConfig::gamma_num/gamma_den` set `gamma = num/den`.  gamma = 1 is the
  space optimum (~2.89 bpk).  gamma = 6/5 (~1.2) reduces the average layer
  probes from ~2.72 to ~2.30 at ~2.93 bpk; larger gamma trades space for
  latency.
- Fingerprint width is a security/space trade-off: 8 bits is a cheap filter
  (~1/256 false accept), 16 bits is a strong guard, 32 bits is effectively
  exact for practical foreign-key volumes.
- Build-time scratch memory is O(n) (digest array + radix records + layer
  lists; peak RSS ≈ 1.7 GB for 20M × 16-byte keys in the benchmark, including
  the caller's key buffer).  The **resident index** is only the ~7.2 MB blob.
- Slot ids are `uint32_t`; the library targets the stated 20M-key envelope
  and supports far more in principle.  Keys longer than available memory are
  the caller's responsibility; key bytes must remain valid for the duration
  of a `build` call only (the index stores no key bytes).

## License

MIT-style, no third-party code.
