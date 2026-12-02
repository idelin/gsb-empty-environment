# CXL HDM Decoder Security Validation Library

An embeddable, dependency-free C++17 library that parses CXL 2.0/3.0 HDM
(Host-managed Device Memory) decoder register images and enforces the hardware
invariants a host firmware or virtualization monitor (VMM) needs to detect
malicious or corrupted decoder programming: overlapping HPA ranges, illegal
interleave encodings, ranges escaping a host-bridge CFMWS window, out-of-order
endpoint commits, and post-lock re-programming.

## Features

- Little-endian register parsing with explicit bit extraction (no compiler
  C bit-fields, so layout is ABI independent).
- HDM Decoder Capability header and per-decoder blocks: 64-bit Base, 64-bit
  Size, Control (IG / IW / Commit / Committing / Committed / Lock On Commit /
  Target Type) and the 64-bit Target List words.
- Hardware-invariant validation:
  - Base/Size 256MB alignment, non-zero Size, no 64-bit address wrap.
  - Committed same-level HPA ranges never overlap.
  - Downstream decoder ranges are contained in an ancestor host-bridge CFMWS.
  - IW restricted to 1/2/4/8/16 and 3/6/12 ways; target-list popcount must
    match the way count; IG limited to defined 256B-based power-of-two codes.
  - Endpoint decoders are one-way, commit in index order (no skipped index),
    and their contiguous DPA allocation stays within device capacity.
  - RsvdP/Rsvd control bits and Commit/Committed state conflicts are rejected.
- Lock On Commit enforcement through a programmable decoder model.
- HPA-to-DPA routing implementing the CXL XOR-map (power-of-two ways) and
  modulo-map (3/6/12 ways) interleave rules.
- CMake build and a self-contained unit-test suite (no external framework).

## Layout

```
include/cxl/hdm/
  hdm_bits.h          little-endian accessors, bit/range math
  hdm_types.h         HdmCode, HdmError, ValidationReport, HdmResult
  hdm_parser.h        register offsets, field (de)serialization, image parse
  hdm_validator.h     per-decoder and decoder-set invariant checks
  hdm_topology.h      host bridge / CFMWS / root port / endpoint tree
  hdm_router.h        HPA -> target port / DPA translation
  hdm_programmable.h  mutable decoder with Lock On Commit interception
  hdm.h               umbrella header
src/                  implementations
tests/                zero-dependency test framework and 57 test cases
```

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library target `cxl_hdm` is built as an OBJECT library (compiled objects
only) so it links into host firmware or a monitor without requiring a static
archiver. Add the tree with `add_subdirectory(...)` and link `cxl_hdm`, or
compile the sources in `src/` directly. Tests are toggled with
`-DCXL_HDM_BUILD_TESTS=ON|OFF` (default ON). The code uses only the C++17
standard library.

## Usage sketch

```cpp
#include "cxl/hdm/hdm.h"
using namespace cxl::hdm;

// 1. Parse a little-endian register image captured from the device.
auto cap = parseHdmImage(image_bytes, image_size);
if (!cap) { /* cap.error().code */ }

// 2. Validate all decoder-set invariants (root port / switch level).
ValidationReport report = validateDecoderSet(cap.value());

// 3. For a Type-3 endpoint, enforce commit order and DPA capacity.
ValidationReport ep = validateDecoderSet(endpoint_cap,
                                         /*is_endpoint=*/true,
                                         dpa_capacity);

// 4. Translate an HPA once the configuration is trusted.
auto route = routeHpa(cap.value(), hpa);
// route.value().target_port, route.value().dpa_offset

// 5. Reject any mutation once Lock On Commit + Committed are active.
ProgrammableDecoder dec(0);
dec.enableLockOnCommit(true);
dec.setCommit(true);
dec.completeCommit();
auto blocked = dec.setBase(0xdeadbeef);  // HdmCode::LockedDecoder
```

## Topology validation

Build an `HdmTopologyNode` tree rooted at a host bridge. Host bridges declare
`CfmwsWindow` entries; every committed decoder on descendant root ports or
endpoints must fall inside one ancestor window, and root-port target bits must
be enabled by that window. `validateTopology` walks the tree and aggregates
every violation into a single `ValidationReport`.

## Security notes

- Validation never trusts device-reported alignment: every Base, Size and
  window is re-checked against the 256MB boundary and the wrap predicate.
- Overlap checks use half-open intervals and explicit no-wrap predicates, so
  integer overflow cannot be used to smuggle an overlapping decoder through.
- The lock is evaluated on every mutating call; the only documented exit is a
  full decoder reset (`ProgrammableDecoder::reset`).
- Errors carry an `HdmCode`, an optional node/decoder index, and a human
  readable detail string to support audit logging.
