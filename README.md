# smmu_guard

`smmu_guard` is a small, dependency-free C++17 validation library for ARM
SMMUv3 pass-through configuration. It is intended to be linked into a
hypervisor before an SMMUv3 Stream Table, Context Descriptor table, or command
queue batch is made live.

The library is deliberately policy driven and fail-closed:

- `STE.Config == 0b100` (bypass) is rejected.
- A StreamID that is being activated must resolve to an STE with `V == 1`.
- Every table pointer is checked for 64-byte alignment and against the
  configured output address size (OAS).
- Non-zero reserved bits in stream table descriptors, STEs, CDs, CD L1
  descriptors, and commands are rejected.
- VMIDs and ASIDs are tracked across tenants to catch aliases.
- Configuration changes must be followed by covering invalidations and the
  batch must end in `CMD_SYNC`.

## Layout

```
include/smmu_guard/smmu_guard.hpp   Public interface
src/smmu_guard.cpp                 Implementation
tests/test_smmu_guard.cpp          Unit tests
CMakeLists.txt                     Static/shared library and CTest wiring
```

## Build

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library target is built with the requested warning profile:

```
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

`SMMU_GUARD_BUILD_SHARED=ON` selects a shared library. The default is a static
library. `SMMU_GUARD_BUILD_TESTS=OFF` disables the test executable.

## Stream Table

`decode_stream_table()` parses `SMMU_STRTAB_BASE_CFG` and produces a
`StreamTableLayout`:

- `FMT`: linear or 2-level.
- `SPLIT`: 6, 8, or 10 (4 KB, 16 KB, or 64 KB leaf tables).
- `LOG2SIZE`: log2 of the number of StreamIDs covered by the table.

For linear tables, a StreamID indexes a 64-byte STE directly. For 2-level
tables, `LOG2SIZE - SPLIT` bits index the L1 table and `SPLIT` bits index the
leaf table. `L1STD.Span` is validated against its valid `1..SPLIT+1` range,
the leaf index must be inside `2^(Span-1)` entries, and the L2 table pointer
must be aligned to its span-derived table size.

`read_stream_table_entry()` reads the selected L1STD/STE little-endian and
then applies `validate_stream_table_entry()`. It rejects:

- out-of-range StreamIDs,
- unreadable memory,
- misaligned or out-of-OAS table pointers,
- `Span == 0`, oversized spans, and leaf indexes outside the span,
- non-zero reserved L1STD bits,
- unknown/unsafe STE configs, including the fully bypassing `0b100`,
- Stage-1 CD pointer/`S1CDMax`/format problems,
- Stage-2 VMID, `S2T0SZ`, `S2SL0`, `S2TG`, `S2AA64`, and `S2TTB` problems.

The supported translating configs are:

| Config | Meaning |
| --- | --- |
| `0b101` | Stage-1 only |
| `0b110` | Stage-2 only |
| `0b111` | Nested Stage-1 + Stage-2 |

`0b000` (abort) is accepted as a safe non-translating entry. Configs that
enable Stage-1 bypass are rejected; `0b100` is reported as
`BypassForbidden`.

## Context Descriptors

`read_context_descriptor()` supports linear and 2-level CD tables:

- `S1ContextPtr` is 64-byte aligned and in OAS.
- Linear CD capacity is `2^S1CDMax`.
- 2-level CD uses 1024-entry leaf tables; the L1 descriptor must have `V=1`
  and a 4 KB-aligned L2 pointer.
- Every CD must have `V=1`, `AA64=1`, valid `T0SZ`/`T1SZ`, a valid
  `TG0`/`TG1` granule (4 KB, 16 KB, or 64 KB), and an aligned in-OAS
  `TTB0`/`TTB1` whenever that translation regime is enabled.
- `EPD0=1` together with `EPD1=1` is rejected as an effective Stage-1
  disablement. A disabled regime with a non-zero TTB is also rejected.

`IsolationAuditor` combines the STE and CD walk with tenant bookkeeping:

- one VMID may not belong to two tenants,
- one tenant may not be rebound to a different VMID,
- reusing a VMID with a different `S2TTB`/`S2T0SZ`/`S2SL0`/`S2TG` is a
  conflict,
- the same `(VMID, ASID)` pair may not alias a different Stage-1 context,
- Stage-1-only streams use VMID namespace 0, so the same ASID used by two
  tenants is detected,
- `verify_active_range()` rejects any active StreamID whose selected STE
  has `V == 0`.

## Command Queue

`CommandEntry` parses 128-bit little-endian command entries and checks opcode
fields and bounds. Builders are provided for:

- `CMD_CFGI_STE`
- `CMD_CFGI_ALL`
- `CMD_CFGI_CD`
- `CMD_CFGI_CD_ALL`
- `CMD_TLBI_NH_ALL`
- `CMD_TLBI_NH_ASID`
- `CMD_TLBI_EL2_ALL`
- `CMD_TLBI_S12_VMALL`
- `CMD_TLBI_S2_IPA`
- `CMD_TLBI_NSNH_ALL`
- `CMD_SYNC`

`CommandSequenceValidator` records invalidation requirements and consumes the
command batch in order. It verifies that:

- a modified STE has a covering `CMD_CFGI_STE` or `CMD_CFGI_ALL`,
- a modified CD has a covering `CMD_CFGI_CD`/`CMD_CFGI_CD_ALL` or
  `CMD_CFGI_ALL`,
- Stage-1 TLB entries are flushed for the affected `(VMID, ASID)`,
- Stage-2 entries are flushed for the affected `(VMID, IPA)`,
- a page is not reused before its Stage-2 mapping is invalidated,
- a tenant is not reclaimed before a VMID-wide invalidation
  (`CMD_TLBI_S12_VMALL`, `CMD_TLBI_EL2_ALL`, or `CMD_TLBI_NSNH_ALL`),
- every non-empty batch ends in `CMD_SYNC`, and `CMD_SYNC` is not used while
  requirements are still outstanding.

## Example

```cpp
#include "smmu_guard/smmu_guard.hpp"

smmu::ValidationPolicy policy;
policy.platform.oas_bits = 48;

smmu::MemoryMap memory;
memory.add_region(0, table_storage, table_storage_size);

auto layout = smmu::decode_stream_table(
    smmu::extract_stream_table_base(strtab_base_register),
    strtab_base_cfg, policy);
if (!layout.ok()) {
  // Reject the configuration; inspect layout.diagnostics().
}

smmu::IsolationAuditor auditor(policy);
auto stream = auditor.verify(*layout, memory, stream_id, tenant_id, ssid);
if (!stream.ok()) {
  // Reject the device before enabling DMA.
}

smmu::CommandSequenceValidator commands(policy);
commands.note_ste_write(stream_id);
commands.require_stage1_invalidation(stream->vmid.value_or(0),
                                     stream->asid.value_or(0));
commands.feed(smmu::CommandBuilder::cfgi_ste(stream_id));
commands.feed(smmu::CommandBuilder::tlbi_nh_asid(
    stream->vmid.value_or(0), stream->asid.value_or(0)));
commands.feed(smmu::CommandBuilder::sync());
if (!commands.finish().ok()) {
  // Reject the command batch.
}
```

## Notes

- The implementation is portable C++17 and performs explicit byte-wise
  little-endian loads/stores; it does not require unaligned host accesses.
- No exception is thrown by validation paths. `Result<T>` exposes
  `ok()`, `value()`, and `diagnostics()`.
- The public policy is fail-closed by default. Tighten or relax independent
  checks (for example, platform OAS/ID widths) through `ValidationPolicy`.
