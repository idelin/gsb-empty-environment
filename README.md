# Cuckoo Filter Core Library (C++17, header-only, zero dependencies)

An embeddable Cuckoo Filter intended to replace a Bloom Filter in a storage
engine's filtering layer: it keeps high space efficiency while adding dynamic
deletion and a strict **zero-false-negative** invariant.

## What is implemented

- Power-of-two bucket count with **4 fixed slots per bucket**, stored in a
  compact bit-packed layout (no padding between fingerprints).
- Runtime-selectable fingerprint width: **8, 12, or 16 bits**. Zero is the
  permanent empty-slot sentinel; any fingerprint that hashes to zero is
  remapped to one, so a legal fingerprint is always non-zero.
- Strictly reflexive alternative-bucket mapping
  `i2 = i1 XOR (hash(fp) AND table_mask)`. Because the same power-of-two mask
  is XORed on both sides, `alternate(alternate(i1)) == i1` exactly.
- Insertion with bounded displacement (MaxKicks). If the kick-out path cannot
  find an empty slot, every displaced fingerprint (with its anchor and stored
  primary index) is rolled back in reverse journal order, so a failed insert
  is never partially observable.
- Doubling rehash. Each slot stores the unmasked primary bucket index plus a
  one-bit anchor (primary vs alternative), letting the table double using only
  data already held in the slots — no original keys required.
- Exact-count safe deletion backed by a key-hash registry. An absent key
  (including one whose fingerprint merely collides with a present key) is
  rejected without touching the table, preventing an accidental deletion from
  creating a false negative for a real key.

## Layout

For `B` buckets and fingerprint width `w`:

- Fingerprint payload: `B * 4 * w / 8` bytes, tightly bit-packed.
- Anchor bitmap: `B * 4` bits (one bit per slot).
- Primary index array: `B * 4` 32-bit values.

The fingerprint payload matches the canonical cuckoo-filter density; the
anchor and primary-index arrays are side metadata required for exact deletion
and lossless doubling.

## Load factor by fingerprint width

The achievable single-table load depends on how many distinct fingerprints
exist relative to the number of buckets:

- 16-bit: consistently above 90% (measured ~92-97%).
- 12-bit: above 90% when the fingerprint space dominates the bucket count
  (roughly 4+ fingerprints per bucket).
- 8-bit: only 255 non-zero fingerprints exist, which structurally caps the
  single-table load around 50-65%. This is an inherent property of very short
  fingerprints, not an implementation defect; correctness and zero false
  negatives still hold at every load.

## Usage

```cpp
#include "cuckoofilter/cuckoo_filter.hpp"

cuckoofilter::CuckooFilterConfig config;
config.expected_items = 4096;
config.fingerprint_bits = cuckoofilter::FingerprintBits::k12;
config.max_kicks = 500;
cuckoofilter::CuckooFilter filter(config);

filter.add(some_key);                 // also accepts (const uint8_t*, length)
if (filter.contains(some_key)) { /* ... */ }
filter.remove(some_key);              // returns kNotPresent if never inserted
```

## Building and testing

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Sanitizer build:

```sh
cmake -S . -B build-asan -DCUCKOO_FILTER_ENABLE_ASAN=ON
cmake --build build-asan -j
ASAN_OPTIONS=detect_leaks=0 ./build-asan/cuckoo_filter_tests
```

The suite covers bit-packing round trips, involution reflexivity, the zero
sentinel, high-load random insert/remove churn, atomic kick-out rollback,
lossless doubling across many rehashes, fingerprint-collision-safe deletion,
exact duplicate multiplicity, and seeded deterministic layouts.
