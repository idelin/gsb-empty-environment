# ebmlsafe

An embeddable, zero-dependency C++17 static library for offline hardening
parsing of untrusted Matroska / WebM (`.mkv` / `.webm`) EBML containers.
It is intended to run **before** a media pipeline ever hands bytes to a
decoder: it reconstructs the raw EBML element tree, audits `SeekHead`
pointer integrity, and cross-checks `Tracks` / `Cluster` block references and
lacing boundaries.

## Threat model

The parser rejects the following malformed / hostile inputs with a typed
error code instead of trusting them:

- non-shortest (over-long), all-zero, all-ones or > 4 byte Element ID VINTs;
- non-shortest Data Size VINTs and 64-bit range / wrap-around overflows;
- unknown-sized (all-ones) VINTs anywhere except `Segment` / `Cluster`;
- child elements whose `[pos, pos + size)` range escapes the parent;
- master element nesting deeper than 32 levels (depth bombs);
- `SeekHead` entries pointing outside the `Segment`, at the wrong element,
  or forming self / mutual reference cycles;
- duplicate or zero `TrackNumber` values and blocks referencing undeclared
  tracks;
- Xiph / fixed-size / EBML lacing headers whose frame counts or accumulated
  frame sizes exceed the enclosing block payload.

## Layout

- `include/ebmlsafe/ebml_parser.hpp` - public API, error codes and data model;
- `src/ebml_parser.cpp` - strict VINT decoder, element tree and auditors;
- `tests/ebml_parser_test.cpp` - self-contained unit / attack tests;
- `CMakeLists.txt` - static library `ebmlsafe` and `ebmlsafe_tests`.

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Both targets compile with
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow -Wpedantic
-Werror`; the build is warning-free. Only the C++17 standard library is used,
there are no third-party dependencies.

## Minimal usage

```cpp
#include "ebmlsafe/ebml_parser.hpp"

ebmlsafe::Document doc;
ebmlsafe::ParseError err;
if (!ebmlsafe::parseBuffer(bytes, size, doc, err)) {
  // err.code is a typed ebmlsafe::ErrorCode, err.offset locates the element.
  return reject(ebmlsafe::toString(err.code), err.offset);
}
for (const auto& block : doc.blocks) {
  // block.trackNumber is guaranteed to exist in doc.tracks and every
  // block.frameSizes entry is proven to fit inside the block payload.
}
```

## Security invariants

- Every known-sized element is checked with overflow-safe addition so that
  `dataPos + dataSize` cannot wrap, and the resulting half-open range must be
  fully contained in the nearest parent's data region.
- Unknown-sized elements consume only the remainder of their enclosing
  region, so an all-ones VINT on a leaf cannot swallow following elements.
- `SeekPosition` values are resolved relative to the `Segment` data origin,
  bounds-checked, and required to land exactly on a header whose Element ID
  matches the accompanying `SeekID`; traversal through `SeekHead` pointers
  tracks the active offset path and aborts on the first repeated offset.
- Block lacing is fully decoded (including signed EBML delta VINTs) and the
  sum of every declared frame is proven to fit inside the block payload
  before any frame offset is reported to the caller.

## Test matrix

The test suite synthesizes containers byte-for-byte and covers: valid
`webm` / `matroska` documents, unknown-sized `Segment` / `Cluster`, all three
lacing modes with exact frame-size assertions, over-long Element IDs, leaf
unknown-size rejection, self and mutual `SeekHead` cycles, out-of-parent
children, depth bombs, duplicate tracks, unknown track references and Xiph /
EBML lacing overflow / underflow attacks.
