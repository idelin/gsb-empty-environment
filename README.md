# gsb_cspace_cdt

A C++17-only host library for verifying a seL4-style 64-bit CSpace resolver,
Untyped watermark allocation, and Capability Derivation Tree (CDT) revocation.

The library is intentionally a deterministic verification model: it does not
perform kernel operations or use dynamic kernel allocators. It provides exact
lookup/error codes, bounded CNode configuration, checked Retype arithmetic and
alignment, rights/badge derivation rules, and recursive CDT revocation.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The test executable can also be run directly:

```sh
./build/gsb_tests
```

The project uses only the C++17 standard library. CMake builds the static
library target `gsb_capability` and the CTest target `gsb_tests`.

## Public API

Include `gsb/capability_system.hpp` and link against `gsb_capability`:

- `gsb::CapabilitySystem` owns CNodes, capability records, CDT edges, Untyped
  objects, and allocated kernel objects.
- `gsb::CNodeConfig` validates `radix_bits`, `guard_bits`, and `guard_value`.
  Dense host CNodes support at most 20 radix bits so the slot table cannot
  overflow or request an unbounded allocation.
- `gsb::encode_cptr` packs high-order-first `CPtrStep` descriptors into a
  64-bit CPtr using the same bit order as the resolver.
- `gsb::CapabilitySystem::lookup` runs the iterative multi-level state machine
  and returns `gsb::LookupResult` with precise `gsb::LookupError` values.
- `gsb::CapabilitySystem::retype` aligns and advances an Untyped watermark,
  checks multiplication/space overflow, verifies destination slots are empty,
  creates object capabilities, and records CDT edges from the Untyped cap.
- `gsb::CapabilitySystem::copy` and `mint` reject rights expansion and changes
  to an already non-zero Badge.
- `gsb::CapabilitySystem::revoke` recursively clears a CDT subtree and all slots
  referencing its capabilities.
- `gsb::CapabilitySystem::reset_untyped_watermark` resets `free_index` only
  after every allocation belonging to that Untyped is revoked.
- `gsb::CapabilitySystem::verify_integrity` checks slot/capability location,
  CDT parent edges, watermark bounds, and live allocation overlap.

## Resolution semantics

For each CNode level, with `remaining_bits` initially 64:

1. Reject the level if `guard_bits + radix_bits > remaining_bits`.
2. Extract the top `guard_bits` bits of the remaining CPtr window and compare
   them exactly with `guard_value`. `guard_bits == 0` compares zero bits and
   requires the configured guard value to be zero.
3. Extract the next `radix_bits` bits as the slot index.
4. Stop successfully when all bits are consumed or the selected capability is
   not a CNode.
5. Otherwise continue with the selected CNode. Repeated CNode IDs produce
   `CNodeCycle`; exceeding `LookupOptions::max_steps` produces
   `DepthLimitExceeded`.

Failure codes include `GuardMismatch`, `InsufficientRemainingBits`,
`DepthLimitExceeded`, `CNodeCycle`, `SlotEmpty`, and invalid
configuration/reference errors.

## Covered tests

`tests/test_capability.cpp` contains ten regression cases covering:

- Multi-level CNode addressing and terminal capability identity.
- Zero-width guards and nested zero-guard paths.
- Guard mismatch at root and child levels.
- Initial and deeper `guard + radix > remaining` boundaries plus exact
  64-bit exhaustion.
- CNode cycles and explicit recursion-step limits.
- Untyped alignment, checked count/size overflow, space exhaustion, and
  occupied destination slots.
- `Mint` rights escalation, Badge tampering, and valid Badge-preserving
  downgrade; `Copy` rights monotonicity and occupied destinations.
- Leaf and root CDT revocation cascades, watermark busy/reset conditions, and
  safe memory reuse after reset.
- Revoking an Untyped capability through the complete CDT.
- CNode width/guard configuration validation and integrity invariants.
