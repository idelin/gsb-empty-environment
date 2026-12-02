# FF-A v1.1 Memory Transaction Verifier

A embeddable, C++17-only verification library for Arm FF-A v1.1 memory
transaction descriptors used by `FFA_MEM_SHARE`, `FFA_MEM_LEND`, and
`FFA_MEM_DONATE`. It has no third-party dependencies and provides both a
checked little-endian parser and an in-process SPMC memory-handle state machine.

The library is intended for SPMC/host memory-management code that receives an
untrusted RX/TX descriptor from an NS-VM or endpoint. All parsed values are
copied into owning C++ structures; the parser never retains a pointer into the
input buffer.

## Build And Test

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The default CTest target is `ffa_verify_tests`, a standalone zero-dependency
test executable. The library target is `ffa_verify`; consumers can link it with
`target_link_libraries(your_app PRIVATE ffa_verify)` and include
`ffa_verify/ffa_verify.hpp`.

On a minimal macOS toolchain where `/usr/bin/ar` is an Xcode-select stub, the
CMake file prefers `/Library/Developer/CommandLineTools/usr/bin/ar` when that
tool exists. A caller can also supply `-DCMAKE_AR=... -DCMAKE_RANLIB=...`.

## Wire Format Implemented

All multi-byte integers are decoded as little-endian values through checked
readers. The parser never casts the untrusted buffer to a packed wire struct.

### Memory transaction header (48 bytes)

| Offset | Size | Field |
|---:|---:|---|
| `0` | 2 | `sender_id` |
| `2` | 2 | `attributes` (v1.1 16-bit attribute word; high byte MBZ) |
| `4` | 4 | `flags` |
| `8` | 8 | `handle` |
| `16` | 8 | `tag` |
| `24` | 4 | `endpoint_mem_access_size` (`16` for FF-A v1.1) |
| `28` | 4 | `endpoint_count` |
| `32` | 4 | `endpoint_offset` (16-byte aligned, normally `48`) |
| `36` | 4 | Reserved, must be zero |
| `40` | 8 | Reserved, must be zero |

### Endpoint memory access descriptor (16 bytes)

| Offset | Size | Field |
|---:|---:|---|
| `0` | 4 | `ffa_mem_access_perm` |
| `4` | 4 | Composite region offset, relative to descriptor base |
| `8` | 8 | Reserved, must be zero under strict policy |

The 32-bit access-permission word is decoded as:

- bits `15:0`: receiver/endpoint ID;
- bits `23:16`: data access (`0` none, `1` read-only, `2` read-write);
- bits `31:24`: permission flags, with bit `0` as executable and all other
  bits reserved;
- read-write plus executable is rejected.

The 32-bit transaction `flags` word decodes the low control bits for
clear-before-map, time slicing, and clear-after-relinquish, plus the 2-bit
transaction type field at bits `4:3`:

- `FFA_MEM_SHARE`: `0x08`;
- `FFA_MEM_LEND`: `0x10`;
- `FFA_MEM_DONATE`: `0x18`.

All other flag bits are reserved and must be zero.

### Composite memory region

| Offset | Size | Field |
|---:|---:|---|
| `0` | 4 | Total `page_count` |
| `4` | 4 | Address-range count |
| `8` | 8 | Reserved, must be zero |
| `16` | variable | `ffa_mem_region_addr_range[]` |

Each address range is 16 bytes:

| Offset | Size | Field |
|---:|---:|---|
| `0` | 8 | Physical base address |
| `8` | 4 | Page count |
| `12` | 4 | Reserved, must be zero |

## Validation Rules

The parser and `verify_transaction()` enforce:

- fixed headers, endpoint arrays, composite headers, and range arrays stay
  within the input buffer;
- offset/count/stride/products use overflow-checked arithmetic;
- endpoint offsets and descriptor strides are validated before indexing;
- every physical base is 4 KiB aligned;
- every range has a nonzero page count;
- `base + page_count * 4096` does not wrap the 64-bit address space;
- constituents inside each composite region are sorted and checked for overlap;
- the sum of constituent page counts exactly equals composite `page_count`;
- reserved wire fields and reserved permission/attribute/flag bits are zero;
- invalid data-access encodings and writable-plus-executable permissions are
  rejected;
- the 16-bit attribute word is checked for reserved high bits and known
  cacheability/shareability encodings, including the canonical
  normal/write-back/inner-shareable low-byte value `0x2F`;
- duplicate receiver IDs are rejected;
- `FFA_MEM_DONATE` contains exactly one receiver;
- descriptor transaction-type bits match the requested Share/Lend/Donate
  operation.

## Handle State Machine

`ffa_verify::MemoryRegistry` tracks accepted transactions by handle.

- `submit()` / `submit_bytes()` first run descriptor verification and then
  register the transaction.
- `retrieve()` validates the handle, exact `tag`, receiver endpoint ID, and
  permission subset. A requested permission may be narrower than the granted
  permission; privilege escalation is rejected.
- `relinquish()` records that a retrieved endpoint has released its mapping.
- `reclaim()` is accepted only for the current owner and only after every
  retrieved endpoint has relinquished.
- For Share and Lend, the original sender remains owner and may reclaim after
  all retrieved receivers relinquish.
- For Lend, `sender_access_allowed()` returns false while the transaction is
  active, modeling suspension of sender access.
- For Donate, ownership is assigned to the sole receiver when the transaction
  is accepted. The original sender's reclaim call returns
  `OwnershipTransferred`; the receiver closes the lifecycle after retrieve and
  relinquish.

Cross-transaction physical aliasing is tracked while handles are active:

- an active Lend or Donate interval blocks overlapping Share/Lend/Donate
  transactions;
- a new Lend or Donate also blocks overlap with any active transaction;
- Share/Share overlap is not treated as a duplicate exclusive transfer because
  FF-A permits multiple sharing relationships; the targeted repeated-lend attack
  is blocked.

After a successful reclaim, the intervals are removed from active overlap
tracking and the handle is marked reclaimed.

## Example

```cpp
#include "ffa_verify/ffa_verify.hpp"

using namespace ffa_verify;

int main() {
    DescriptorSpec spec;
    spec.handle = 0x1000;
    spec.tag = 0x2000;
    spec.endpoints.push_back(
        EndpointSpec{0x3001, DataAccess::ReadWrite, false,
                      {AddressRange{0x80000000ULL, 2U, 0U}}});

    std::vector<std::uint8_t> wire = build_descriptor(spec, TransactionKind::Lend);
    ParseResult parsed = parse_and_verify(wire.data(), wire.size(),
                                         TransactionKind::Lend);
    if (!parsed.ok()) {
        return 1; // parsed.status.code / parsed.status.detail
    }

    MemoryRegistry registry;
    SubmitOutcome submitted =
        registry.submit(parsed.transaction, TransactionKind::Lend);
    if (!submitted.ok()) return 1;

    registry.retrieve({submitted.handle, spec.tag, 0x3001,
                       DataAccess::ReadOnly, false});
    registry.relinquish({submitted.handle, 0x3001});
    registry.reclaim({submitted.handle, spec.sender_id});
    return 0;
}
```

`build_descriptor()` is a public test/fixture builder and is also useful for
host-side generators. Production SPMC code can instead call
`parse_descriptor()` directly on the copied RX/TX buffer.

## Test Coverage

`tests/test_ffa_verify.cpp` contains 103 assertion checks across nine test
groups:

- complete v1.1 header/EMAD/composite field decoding;
- Share with multiple endpoints, retrieve/relinquish/reclaim ordering;
- Lend normal flow and sender-access suspension;
- Donate single-receiver flow, permanent ownership transfer, and owner close;
- duplicate and partially overlapping Lend interception, including overlap
  with a later Share and reuse after reclaim;
- early Reclaim while a retrieved receiver has not relinquished;
- truncated/null buffers, endpoint offset/count overflow and OOB, alignment,
  composite OOB, page-count mismatch, zero pages, address wrap, overlap, and
  misalignment;
- W+X, reserved bits in access descriptors/header words/attribute words,
  invalid attributes, and transaction-type mismatch;
- forged receiver ID, wrong tag, write/exec permission escalation, and unknown
  handle Retrieve attempts.

The tests also pass under AddressSanitizer and UndefinedBehaviorSanitizer on the
development platform.

## Scope

This library verifies descriptor semantics and models the SPMC handle
state machine. It does not implement SMC calling conventions, RX/TX buffer
management, fragmented `FFA_MEM_FRAG_RX/TX` transfer, or actual stage-1/stage-2
page-table mapping. Those responsibilities remain in the surrounding SPMC.
