# FastPFOR — Patched Frame-of-Reference Codec (C++17)

A dependency-free FastPFOR encoder/decoder for embedded search engines and
columnar stores. It compacts 128-element `uint32_t` blocks by selecting an
optimal main bit width `b` and moving the high bits of outlier values into a
separate patch area, so a single wide jump no longer inflates the whole block.

Builds cleanly with
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror`.

## Features

- **Optimal width decision.** For each 128-value block a bit-width histogram is
  built and every `b in [0, 32]` is scored with
  `128 * b + exception_count * (8 + (max_b - b))`; the minimum-cost
  `(b, max_b)` pair is chosen (smallest `b` on ties). An all-zero block selects
  `b == 0` and carries zero payload.
- **Split packing + patch table.** The low `b` bits of all 128 values are
  bit-packed into 32-bit words. Every value with `v >= (1ULL << b)` is an
  exception: its one-byte in-block index and its high `c = max_b - b` bits are
  stored separately. Decoding unpacks the main area, then ORs each patch back
  with `high << b`.
- **Delta-1 mode.** Non-decreasing arrays can be encoded as first-order
  deltas (the first value uses an implicit zero base).
- **Skip-list `AdvanceTo`.** A block directory stores each block's byte offset
  and maximum value, letting `Reader::advance_to(target)` binary-search and
  skip whole 128-element blocks without decoding them.
- **VByte tail.** Fewer than 128 trailing values use variable-byte encoding.
- **Corruption defense.** Every read is bounds-checked; invalid magic, widths,
  patch indices, over-long VByte integers, delta overflows and inconsistent
  directories throw `CorruptStreamException`.

## Stream layout

All multi-byte integers are little-endian.

```
Header (20 bytes): magic | version | flags | full_blocks | tail_length
Repeated full blocks:
  block header: main_width(1) patch_width(1) exception_count(1)
  main area:    ceil(128 * main_width / 32) packed uint32 words
  indices:      exception_count one-byte in-block indices (sorted)
  patches:      ceil(exception_count * patch_width / 32) packed uint32 words
Tail (0..127 values): VByte integers
Footer:
  footer magic | full_blocks | tail_length | tail_prefix
  for each block: byte offset (uint64) | block maximum (uint32)
```

## API

```cpp
#include "fastpfor/fastpfor.h"

std::vector<uint8_t> fastpfor::encode(const uint32_t*, size_t, DeltaMode);
std::vector<uint32_t> fastpfor::decode(const uint8_t*, size_t);

fastpfor::Reader reader(stream.data(), stream.size());
size_t index = reader.advance_to(target);  // lower_bound, blocks skipped
uint32_t value = reader.at(index);         // random access, block cached
```

`DeltaMode::kRaw` stores values directly; `DeltaMode::kDelta1` stores deltas
and requires non-decreasing input. A fixed-buffer overload and
`max_compressed_size` are provided for zero-allocation integration.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The test suite covers 1%-20% outlier mixes, all-zero and all-`UINT32_MAX`
boundaries, exact `advance_to` lookups, VByte tail lengths, corruption
rejection and randomized lossless round trips.
