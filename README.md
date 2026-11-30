# TDX PAMT / Secure EPT SEAMCALL Validator

`tdx_validation` is a dependency-free C++17 library for a TDX-capable host VMM.
It validates a proposed `TDH.MEM.*` SEAMCALL sequence against a sparse model of
the three-level PAMT and the 4-level or 5-level Secure EPT (SEPT) before the
sequence is submitted to the TDX Module.

The library is fail-closed: a rejected step is not applied, so the caller never
continues a sequence from a partially updated metadata state.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library and tests are compiled with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

CMake targets:

- `tdx_validation` / `tdx::validation`: static library.
- `tdx_validation_tests`: self-contained unit tests, no test framework.
- `tdx_validation_example`: a complete ADD(512) -> PROMOTE -> BLOCK -> TRACK
  -> REMOVE sequence.

Public headers are under `include/tdx`. Include either
`#include "tdx/validation.hpp"` or the convenience umbrella
`#include "tdx_validation.hpp"`.

## Embedding example

```cpp
#include "tdx/validation.hpp"

tdx::TdxValidator validator(tdx::TdxConfig::four_level());
validator.register_vcpu(/*vCPU=*/1, /*TD TDR=*/td, /*epoch=*/1);

std::vector<tdx::Seamcall> sequence = build_candidate_sequence();
const tdx::ValidationReport report = validator.validate(sequence);
if (!report.ok()) {
    const tdx::Violation& violation = *report.first_violation();
    std::cerr << "reject " << tdx::to_string(violation.operation)
              << " at step " << violation.step_index
              << " frame=0x" << std::hex << violation.conflicting_frame
              << " gpa=0x" << violation.gpa
              << " code=" << tdx::to_string(violation.code)
              << " blocked_epoch=" << std::dec
              << violation.tlb.blocked_epoch
              << " td_epoch=" << violation.tlb.current_epoch
              << '\n';
}
```

`validate()` runs against an isolated copy and does not mutate the validator.
Use `apply()` or `apply_sequence()` when the caller also wants to commit
accepted metadata to its validator instance.

## PAMT model

`Pamt` records `(level, frame) -> {type, owner, bepoch}`. Levels are
`LEVEL_1G`, `LEVEL_2M`, and `LEVEL_4K`. The default value for an unrecorded
frame is `PT_NDA`, so a 1 GB range does not need eager allocation of 262,144
records.

`PAGE_ADD` and `PAGE_AUG` require:

- The physical frame is 4 KB aligned.
- The existing 4 KB PAMT entry is `PT_NDA`.
- No PAMT entry for the same physical frame, at any level, has a different
  non-zero `OWNER`.
- No live SEPT mapping of another TD still resolves to that frame.
- The requested allocation type is `PT_REG` or `PT_EPT`.

`REMOVE` transitions all PAMT records in the removed physical range to
`PT_NDA`, clears ownership, and stores the current TD epoch in `BEPOCH`.

## Promotion and demotion

`PROMOTE` accepts a 2 MB or 1 GB target:

- 2 MB target: 512 contiguous 4 KB SEPT children.
- 1 GB target: 512 contiguous 2 MB SEPT children.

Every immediate child must:

- Have a PAMT entry owned by the target TD.
- Be in `MAPPED` state.
- Have the exact expected GPA and HPA.
- Have the child page size expected for the target level.
- Use one consistent set of permissions (and the call permissions when
  `enforce_permissions` is set).

The aggregate target GPA/HPA must be naturally aligned. Permissions and state
are inherited from the verified children.

`DEMOTE` replaces the aggregate entry with exactly 512 children. Each child
inherits the parent's state (`PENDING`, `MAPPED`, or `BLOCKED`), permissions,
epoch, and, for a blocked parent, the blocked epoch/track generation. Every
child PAMT page must exist with the same owner and type as the parent.

For a 2 MB parent, the 512 children are 4 KB entries. For a 1 GB parent the
children are 2 MB entries, matching the TDX promotion hierarchy; a subsequent
2 MB DEMOTE expands each child to 4 KB.

## SEPT and epoch protocol

Private SEPT GPAs must not have the configured SHARED bit set:

- 4-level default: bit 47.
- 5-level default: bit 51.

The position is configurable through `TdxConfig::shared_bit_position`. A shared
GPA in any private ADD/PROMOTE/DEMOTE/BLOCK/REMOVE operation is rejected with
`SHARED_BIT_IN_PRIVATE` before any state changes.

The verified replay sequence for safe physical page reuse is:

```text
MAPPED/PENDING -> BLOCK -> TDH.MEM.TRACK -> all active vCPUs leave old epoch
              -> REMOVE -> PAMT PT_NDA
```

`REMOVE` is rejected unless:

- The SEPT entry is `BLOCKED`.
- At least one `TDH.MEM.TRACK` occurred after `BLOCK`.
- The TD epoch is strictly greater than the entry's blocked epoch.
- Every active vCPU for that TD has an epoch greater than or equal to the
  current TD epoch.

Rejected removals include structured `TlbEpochEvidence`: blocked epoch, current
TD epoch, number of tracks since block, active vCPU epochs, and the stale vCPU
subset.

The VMM must update vCPU epochs through `update_vcpu_epoch()` or deactivate
exited vCPUs through `deactivate_vcpu()` before retrying `REMOVE`.

## SEPT page-table reclamation

The VMM registers SEPT table pages and their slot occupancy:

```cpp
tdx::SeptTablePage table;
table.td = td;
table.frame = table_hpa;
table.level = 1;             // leaf table in this example
table.gpa_base = gpa_base;
validator.register_sept_table(table);
validator.set_sept_table_slot(td, table_hpa, slot, true);
```

`RECLAIM_SEPT_PAGE` (the library-side precondition for returning a SEPT table
frame to the allocator) rejects the operation with `NONEMPTY_SEPT_TABLE` while
any of the 512 slots is occupied. The page must also be an owned `PT_EPT` PAMT
page.

## Diagnostics

Every `Violation` contains:

- `code`: stable machine-readable `ViolationCode`.
- `operation`: rejected SEAMCALL kind.
- `step_index`: zero-based index in the validated SEAMCALL sequence.
- `conflicting_frame`: conflicting or offending HPA.
- `gpa`: offending GPA.
- `detail`: human-readable hexadecimal context.
- `tlb`: epoch and vCPU evidence for TLB-safety failures.

Null-terminated conversion helpers are provided for page types, PAMT levels,
SEPT states, page sizes, SEAMCALL kinds, and violation codes.

## Test coverage

`tests/test_validator.cpp` covers:

- Normal 4 KB ADD, 2 MB PROMOTE, DEMOTE, second PROMOTE, BLOCK, TRACK, and
  REMOVE with 512-child inheritance.
- Normal 1 GB PROMOTE and DEMOTE through 512 contiguous 2 MB children.
- REMOVE before TRACK, including step index, conflicting frame, and epoch
  evidence.
- TRACK followed by an active stale vCPU, then successful recovery after the
  vCPU exits the old epoch.
- Cross-TD PAMT ownership and live SEPT physical-frame aliasing.
- Non-contiguous physical frames during PROMOTE.
- SHARED-bit injection for both 4-level and 5-level configurations.
- Rejection of non-empty SEPT table page reclamation.
- Rejection of PROMOTE when a child is not `MAPPED`.

## Scope

The library validates VMM-owned metadata and proposed call ordering. It is not
a TDX Module replacement, does not execute SEAMCALLs, and cannot attest that
the supplied VMM metadata faithfully reflects hardware state. The embedding VMM
must update PAMT/SEPT/vCPU/TLB observations before invoking validation.
