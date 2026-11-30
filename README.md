# SMMUv3 Nested Translation Emulator

Zero-dependency, header-only C++17 model of the Arm SMMUv3 structures used by
KVM/VFIO on ARM64. It implements:

- linear and two-level stream tables, including `L1STD.Span` validation;
- 64-byte `STE` and `CD` encode/decode;
- all five `STE.Config` routes: Abort, Bypass, Stage-1-only, Stage-2-only and
  nested Stage-1 + Stage-2;
- Stage-1 and Stage-2 AArch64 long-descriptor walks for 4 KB, 16 KB and 64 KB
  granules;
- nested Stage-1 descriptor and `CD` fetches through Stage-2, with permission
  intersection and `EVENTQ` fault reporting;
- a combined TLB keyed by `(StreamID, VMID, ASID, VA)`;
- a wrap-bit `CMDQ` with `CFGI_STE`, `CFGI_CD`, `TLBI_NH_ASID`,
  `TLBI_S12_VMALL` and `CMD_SYNC`.

The public interface is in `include/smmuv3/smmuv3.hpp`. All source is standard
library only.

## Build And Test

```sh
cmake -S . -B build
cmake --build build
cd build && ctest --output-on-failure
```

The interface target applies the required warning set:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Basic Use

```cpp
#include <smmuv3/smmuv3.hpp>
#include <array>

smmuv3::FlatMemory memory(32U * 1024U * 1024U);

smmuv3::SmmuConfig config{};
config.stream_table.mode = smmuv3::StreamTableMode::Linear;
config.stream_table.base = 0x1000;
config.stream_table.entries = 256;
config.stream_table.sid_bits = 16;

smmuv3::Smmu smmu(memory, config);

// Program an STE into memory with encode_ste(), or build it directly in tests.
smmuv3::StreamTableEntry ste{};
ste.valid = true;
ste.config = smmuv3::SteConfig::Bypass;

std::array<std::uint8_t, smmuv3::kSteBytes> raw{};
smmuv3::encode_ste(ste, raw.data());
memory.write(0x1000 + 0x20 * 64, raw.data(), raw.size());

const auto result = smmu.translate(0x20, 0x40000000,
                                   smmuv3::AccessType::Read);
if (!result.ok) {
    const smmuv3::Event& event = result.event;
    // event.type, event.s2, event.cls, event.addr, ...
}
```

`translate()` always records unsuccessful translations in the `EVENTQ`.
`EVENTQ` is memory-backed when `eventq_base` and a power-of-two
`eventq_entries` are configured; otherwise an internal queue is used.

## Stream Table Model

For `StreamTableMode::TwoLevel`:

- `SID >> split` indexes the `L1STD` array.
- `SID & ((1 << split) - 1)` indexes the 64-byte `STE` inside the selected L2
  table.
- `L1STD.Span` is bits `[4:0]`, the L2 pointer is bits `[63:6]`, and bit 5 is
  reserved.
- A valid span is `1 .. min(max_l2_span, split + 1)` and `max_l2_span` defaults
  to 11. `Span == 0`, a reserved span, an out-of-range L1 index, or an invalid
  L2 pointer produces `C_BAD_STE`.

`StreamTableConfig::split` defaults to 8, matching the common 256-entry L2
table. `StreamTableConfig::max_l2_span` defaults to 11.

The implemented `STE` layout is documented in `stream_table.hpp`:

- word 0: `V[0]`, `CONFIG[3:1]`, `S1FMT[5:4]`, `S1CDMAX[15:6]`,
  `VMID[31:16]`;
- word 1: 64-byte-aligned `S1CDPTR` (IPA);
- word 2: 64-byte-aligned `S2TTB` (PA);
- word 3: Stage-2 `T0SZ`, granule, `PS`, and AArch64 format bit.

`ContextDescriptor` contains ASID, TTBR0/TTBR1 (IPA addresses in nested mode),
T0SZ/T1SZ, TG0/TG1, EPD0/EPD1 and IPS. `encode_ste()`, `decode_ste()`,
`encode_cd()` and `decode_cd()` are public.

## Nested Translation

With `STE.Config == 0b111`, every Stage-1 memory touch is subject to Stage-2:

1. the `CD` fetch at `S1CDPTR + substream_id * 64`;
2. each Stage-1 table-descriptor fetch at its IPA;
3. the final Stage-1 output IPA.

Stage-1 table bases and descriptor addresses are IPAs; Stage-2 table bases are
PAs. A Stage-2 fault during a `CD` access is reported with `CLASS=CD`; a fault
during a Stage-1 table-descriptor access uses `CLASS=TT`; a fault on the final
input access uses `CLASS=IN`. Every Stage-2 fault sets `S2=1`, and Stage-2 read
permission is checked before a descriptor is consumed.

Effective data permissions are the bitwise intersection of Stage-1 and Stage-2
permissions:

- read: `S1.R && S2.R`;
- write: `S1.W && S2.W`;
- execute: `S1.X && S2.X`;
- privilege availability: `S1.priv && S2.priv`, with unprivileged availability
  tracked separately.

`translate()` defaults to a privileged (EL1-style) DMA access; pass
`privileged=false` for an EL0-style access.

## TLB And CMDQ

`TlbKey` is `(stream_id, vmid, asid, va)`. `TLBI_NH_ASID(vmid, asid)` therefore
cannot evict an entry for another VMID, even when the ASID and VA are equal.
`TLBI_S12_VMALL(vmid)` evicts every entry for that VMID. Direct invalidation
methods on `Smmu` take effect immediately; command-queue invalidations are
queued and become visible when `CMD_SYNC` is processed.

The `CMDQ` stores 16-byte commands in a power-of-two ring. `PROD` and `CONS`
carry an index plus a wrap bit encoded at `1 << log2(entries)`. An illegal
opcode, reserved field, or out-of-range StreamID:

- sets `CONS.ERR`;
- pauses the queue and leaves the bad command at the head;
- writes a `C_BAD_CMDQ` record to the `EVENTQ`.

`CMD_TLBI_NH_ASID` invalidations are deliberately deferred until `CMD_SYNC`,
which provides the invalidation barrier. A translation issued after the TLBI
but before the sync may still observe the old cached entry, matching the
architectural ordering allowance.

## Tests

`tests/test_smmuv3.cpp` covers:

- `L1STD` span zero/out-of-range and two-level routing;
- all five `STE.Config` routes;
- nested success plus Stage-1/Stage-2 read, write and privilege intersection;
- 4 KB, 16 KB and 64 KB Stage-1 granule walks;
- a Stage-1 table page whose Stage-2 mapping is missing (`S2=1`, `CLASS=TT`);
- a Stage-1 table page whose Stage-2 mapping is not readable
  (`F_PERMISSION`, `S2=1`, `CLASS=TT`);
- final Stage-2 faults (`S2=1`, `CLASS=IN`) and `CD` faults (`CLASS=CD`);
- TLB isolation for identical ASID/VA across VMIDs, including direct TLB keys;
- `CMD_SYNC` as the invalidation barrier and VMID-scoped TLBI;
- `CFGI_STE`, `CFGI_CD`, `TLBI_S12_VMALL`, wrap-bit queue cycling,
  illegal-command `CONS.ERR`, and memory-backed `EVENTQ` encoding.

## Scope Limits

The implementation models a 48-bit VA/IPA/PA address space and AArch64
VMSAv8-64 long descriptors with 4 KB, 16 KB or 64 KB granules. It does not model
52-bit LPA, AArch32 table formats, ATS/PRI, stall, secure stream worlds, or
SubstreamID-scoped invalidation beyond the selected `CD` (CFGI_CD is
conservatively scoped to the StreamID). TLB entries are cached by exact VA
rather than page granule.
