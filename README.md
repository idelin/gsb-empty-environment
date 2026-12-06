# SH-4A MMU / Store Queue Isolation Engine

Pure C++17 implementation of an embeddable Renesas SuperH SH-4A MMU and Store Queue
(SQ) isolation layer. It has no third-party dependencies and can be linked into an
SH-4A core simulator for data load/store and instruction-fetch paths.

## Build and Test

```bash
./build.sh
```

The script configures the CMake project, builds `libsh4_mmu.a` and
`sh4_mmu_tests`, then runs CTest. The default build directory is `build/`; override
it with `BUILD_DIR=/path/to/build ./build.sh`.

A direct compiler check is also possible:

```bash
clang++ -std=c++17 -Wall -Wextra -Wpedantic -Iinclude \
  src/mmu_engine.cpp tests/test_mmu_engine.cpp -o sh4_mmu_tests
./sh4_mmu_tests
```

The unit suite contains 173 assertions covering:

- 1 KB, 4 KB, 64 KB and 1 MB page-size masks and physical translation.
- ASID mismatch, shared (`SH=1`) and single-virtual (`SV=1`) matching.
- UTLB and ITLB multiple-hit exceptions.
- User-mode kernel-area rejection above `0x80000000`.
- `PR` read/write adjudication and `D=0` initial-write exceptions.
- `MMUCR.SQMD=1` user-mode SQ write/PREF blocking.
- `PREF` 32-byte flush with `AT=1` UTLB write checks.
- `PREF` with `AT=0`, `QACR0`/`QACR1` decoding and protected-physical-range rejection.
- Successful two-page accesses, denied second segments, and transaction rollback.
- ITLB fetch and `MMUCR.TI` invalidation.

## Layout

- `include/sh4_mmu/sh4_mmu.hpp` — public registers, result types, memory interface and engine API.
- `src/mmu_engine.cpp` — TLB matching, permission checks, transactions and SQ/PREF behavior.
- `tests/test_mmu_engine.cpp` — dependency-free unit tests and CTest entry point.
- `CMakeLists.txt` — static library and test target.
- `build.sh` — configure, build and test script.

## Register Model

The engine uses 32-bit register values and explicit SH-4-compatible masks:

| Register / field | Model encoding |
| --- | --- |
| `MMUCR.AT` | `0x00000001` |
| `MMUCR.SV` | `0x00000002` |
| `MMUCR.TI` | `0x00000004`; writing it invalidates both modeled TLBs and the bit is self-cleared in the stored register |
| `MMUCR.SQMD` | `0x00000200` |
| `PTEH.VPN` | bits `31:10`, mask `0xFFFFFC00` |
| `PTEH.ASID` | bits `7:0`, mask `0x000000FF` |
| `PTEL.V` | bit `0` |
| `PTEL.SZ1:SZ0` | bits `2:1`; code `0=4 KB`, `1=1 KB`, `2=64 KB`, `3=1 MB` |
| `PTEL.PR1:PR0` | bits `4:3` |
| `PTEL.SH` / `C` / `WT` / `D` | bits `5` / `6` / `7` / `8` |
| `PTEL.PPN` | bits `31:10` |
| `QACR0` / `QACR1` | `AREA[2:0]` in bits `4:2`; the decoded physical area base is `(raw >> 2 & 7) << 29` |

`make_ptel(...)` and `pteh_for_virtual_address(...)` construct correctly encoded
entries. `write_mmucr(...)`, `write_qacr(...)`, `add_utlb(...)` and `add_itlb(...)`
provide the register/TLB entry path.

## Matching and Protection Rules

A TLB candidate must be valid and match the page-size-masked VPN. When `SV=0` and
`SH=0`, its `PTEH.ASID` must equal the request ASID. If two or more valid entries
match one UTLB or ITLB lookup, the engine returns `FaultCode::TlbMultiHit` and the
memory or fetch operation is aborted.

The modeled `PR` matrix is:

| `PR` | User read | User write | Supervisor read | Supervisor write |
| --- | --- | --- | --- | --- |
| `0` | no | no | yes | no |
| `1` | yes | no | yes | no |
| `2` | no | no | yes | yes |
| `3` | yes | yes | yes | yes |

A permitted write to an entry with `D=0` returns `FaultCode::InitialWriteFault`
without modifying memory. Simulation software can then set `PTEL.D` and retry,
matching the SH-4 initial-page-write exception flow.

User mode (`SR.MD=0`, represented by `Privilege::User`) cannot access
`0x80000000` and above except for the special Store Queue window
`0xE0000000–0xE3FFFFFF`.

## Store Queue Flow

Writes to the SQ window are accepted into two 32-byte queue slots. With
`MMUCR.SQMD=1`, user-mode SQ writes and user-mode `PREF` flushes are rejected with
`StoreQueuePrivilegeViolation`.

`execute_pref(...)` flushes exactly 32 bytes:

- With `AT=1`, the SQ address is translated through the 64-entry UTLB as a write
  access; `PR` and `D` are enforced and the translated physical address receives
  the burst.
- With `AT=0`, the queue selects `QACR0` or `QACR1`; the decoded QACR physical
  area is checked against ranges added with
  `add_protected_physical_range(...)`. An overlap returns
  `StoreQueueProtectionViolation` before the burst is written.

## Cross-Page Atomicity

Multi-byte accesses are split at the boundary of the matching TLB page size
(4 KB in `AT=0` direct mode). Every segment is translated and authorized
independently. For writes, all destination bytes are snapshotted after
authorization and before commit; if a physical backend write fails, earlier
segments are restored and the outcome is `TransactionRolledBack`. A denied later
segment fails before any write is committed.

## Embedding Example

```cpp
#include "sh4_mmu/sh4_mmu.hpp"

sh4mmu::FlatPhysicalMemory memory(0x00000000u, 4u * 1024u * 1024u);
sh4mmu::MmuEngine mmu(&memory);

mmu.set_at(true);
mmu.set_asid(0x10);
mmu.add_utlb(
    sh4mmu::pteh_for_virtual_address(0x00001000u, 0x10),
    sh4mmu::make_ptel(0x00100000u, sh4mmu::PageSizeCode::FourKiloByte, 3));

const std::uint8_t data[4] = {1, 2, 3, 4};
auto result = mmu.write(0x00001000u, data, sizeof(data),
                        sh4mmu::Privilege::User, 0x10);
if (!result.ok) {
    // Handle result.fault.code as an SH-4 exception/abort condition.
}

auto instruction = mmu.fetch(0x00001000u, 2, sh4mmu::Privilege::User, 0x10);
```

For an existing simulator bus, implement `IPhysicalMemory` and pass its pointer to
`MmuEngine`; the engine does not own the backend.
