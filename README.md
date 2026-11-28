# SMMUv3 DMA Isolation Verifier

Embeddable C++17 static library for independently validating an ARM SMMUv3
configuration before a device is allowed to issue DMA:

- Stream Table geometry (`STRTAB_BASE_CFG` Linear / 2-Level / SPLIT)
- L1 Stream Table Descriptor (`Span`, `L2Ptr` range and alignment)
- 64-byte Stream Table Entry (`STE`) and 64-byte Context Descriptor (`CD`)
- Linear and 2-level CD tables, SSID/PASID range enforcement
- VMSAv8-64 Stage-1 and Stage-2 walks at 4 KB / 16 KB / 64 KB granule
- Nested translation with Stage-2 validation of Stage-1 table pages
- Exact protected-PA / protected-IPA / unauthorized-MMIO range diagnostics

The library has no external dependencies. It only uses the C++17 standard
library and an abstract `MemoryReader`, so it can run in a hypervisor, secure
monitor, firmware test harness, or offline image auditor.

## Build And Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

On a macOS image where `xcode-select` is unavailable, point CMake at the
Command Line Tools compiler explicitly:

```sh
cmake -S . -B build \
  -DCMAKE_CXX_COMPILER=/Library/Developer/CommandLineTools/usr/bin/clang++
```

The library and tests are built with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

Installable artifacts:

```text
lib/libsmmuv3_verifier.a
include/smmuv3/verifier.h
```

## Public API

```cpp
#include "smmuv3/verifier.h"

using namespace smmuv3;

SparseMemory memory(/* physical pages used by SMMU tables */);
// memory.write(...) / memory.map(...)

SmmuVerifierConfig config;
config.stream_table_base = 0x1000'0000;
config.stream_table_base_cfg = 6;          // Linear, 2^6 StreamIDs
config.streams_to_check = {0x21};
config.stream_bindings = {{0x21, 7}};      // StreamID 0x21 -> domain 7
config.protected_physical_regions = {
    NamedRange{"secure-monitor", Range::make(0x8000'0000, 0x10'0000)},
};
config.mmio_apertures = {
    NamedRange{"device-mmio", Range::make(0x9000'0000, 0x1'0000)},
};
config.authorized_mmio_regions = {
    NamedRange{"dma-window", Range::make(0x9000'0000, 0x8'000)},
};

Verifier verifier(config, memory);
Report report = verifier.run();

for (const Diagnostic& diagnostic : report.diagnostics) {
    // stream_id, ssid, security_domain, va/ipa/pa, descriptors
}
for (const ReachableRange& mapping : report.mappings) {
    // va -> ipa -> pa with intersected S1/S2 permissions
}
```

Use `verify_stream(stream_id)` for one stream or
`verify_stream(stream_id, ssid)` for one PASID/SSID. `run()` scans the
configured stream set (or `0 .. min(2^LOG2SIZE, stream_scan_limit)-1`), validates
the complete reachable translation tree, checks cross-domain `S2VMID` reuse,
and records every reachable PA interval.

### Descriptor Decoders

The raw parsers are also public for embedding into existing validators:

```cpp
auto geometry = decode_stream_table_config(strtab_base, strtab_base_cfg);
StreamTableEntryFields ste = decode_ste(raw_ste);
ContextDescriptorFields cd = decode_context_descriptor(raw_cd);
```

## Implemented Bit Layouts

The verifier follows the SMMUv3 Stream Table and VMSAv8-64 layouts:

| Object | Field | Bits |
| --- | --- | --- |
| `STRTAB_BASE_CFG` | `LOG2SIZE` | `[5:0]` |
| `STRTAB_BASE_CFG` | `SPLIT` | `[10:6]` |
| `STRTAB_BASE_CFG` | `FMT` (`0` Linear, `1` 2-Level) | `[17:16]` |
| L1STD | `Span` | `[4:0]` |
| L1STD | `L2Ptr` | `[51:6]` |
| STE word 0 | `V` | `[0]` |
| STE word 0 | `Config` (`4` Bypass, `5` S1, `6` S2, `7` Nested) | `[3:1]` |
| STE word 0 | `S1FMT` | `[5:4]` |
| STE word 0 | `S1ContextPtr` | `[51:6]` |
| STE word 0 | `S1CDMax` | `[63:59]` |
| STE word 2 | `S2VMID` | `[15:0]` |
| STE word 2 | `S2T0SZ` / `S2TG` / `S2PS` / `S2AA64` | `[37:32]` / `[47:46]` / `[50:48]` / `[51]` |
| STE word 3 | `S2TTB` | `[51:4]` |
| CD word 0 | `T0SZ` / `TG0` | `[5:0]` / `[7:6]` |
| CD word 0 | `EPD0` / `V` | `[14]` / `[31]` |
| CD word 0 | `IPS` / `AA64` / `ASID` | `[34:32]` / `[41]` / `[63:48]` |
| CD word 1 | `TTB0` | `[51:4]` |

`TG` encodings are `0 = 4 KB`, `1 = 64 KB`, `2 = 16 KB`; `3` is reserved.
`S1CDMax == N` means SSIDs `0 .. 2^N-1`. For 2-level CD tables each L1
descriptor covers 1024 CDs and its `L2Ptr` is 4 KB aligned.

## Security Checks

- `STE.Config == 0b100` (Bypass) is always a critical violation. Only S1, S2,
  and Nested isolation modes are accepted.
- Stream table base, L1STD L2 pointer, S2TTB, T0SZ/TG combinations, CD TTB0,
  and every page-table base are alignment/range checked.
- Reserved CD bits, reserved STE word 3 bits, invalid TG/T0SZ combinations,
  malformed IPS and out-of-range SSIDs are rejected.
- Nested mode translates every Stage-1 table page through Stage-2 before
  reading it. The Stage-2 leaf must grant read permission.
- Final permissions are `S1 & S2`. The verifier reports any final `W+X` mapping.
- Every reachable PA is intersected with protected physical regions and MMIO
  apertures. Block/page mappings are split at Stage-2 boundaries, so partial
  overlaps are reported with the exact overlapping interval.
- Interval arithmetic tracks the 2^64 carry explicitly; wrapping 64-bit ranges
  are reported as `AddressWrap` instead of silently passing an overlap check.
- The same `S2VMID` used by different `security_domain` bindings is reported as
  `VmidCrossDomainConflict` to catch cross-tenant TLB aliasing.

## Tests

`tests/test_verifier.cpp` covers:

- Bypass (`Config=0b100`) rejection
- 2-level Stream Table traversal and L1STD `Span` overflow
- Linear and 2-level CD traversal / SSID overflow
- Stage-1 mapping, IPS and unauthorized-MMIO slicing
- Nested permission intersection and W+X rejection
- Stage-1 page table resident in protected IPA
- Stage-1 table page requiring Stage-2 read permission
- Cross-security-domain `S2VMID` reuse
- 16 KB and 64 KB Block descriptors partially overlapping protected PA
- Contiguous-bit alignment validation
- 64-bit wrapping protected-range rejection

## Scope Notes

- The walker models one TTBR0 translation regime (`T0SZ/TG0/TTB0/EPD0`) per CD,
  which is the SMMUv3 device context model. Stage-1 TTBR1 is not used by SMMUv3
  context descriptors.
- `MAX_IPA_BITS` defaults to 48 and `MAX_PA_BITS` to 52. Larger encodings are
  rejected unless the embedder raises these limits.
- By default every SSID in `0 .. 2^S1CDMax-1` must have a valid CD. Use
  `verify_all_ssids = false` or `verify_stream(stream_id, ssid)` when only
  allocated PASIDs should be checked.
- `SparseMemory` is a convenience reader for tests and flat-buffer embedders.
  Production users usually implement `MemoryReader` over their stage-2 memory
  accessor or secure-world memory map.
