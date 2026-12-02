# PowerPC64 Radix Firmware Audit Library

`radix_audit` is a zero-dependency C++17 library for offline security auditing
of PowerPC64 OPAL/POWER Radix partition tables (`PATB`), process tables
(`PRTB`), and multi-level Radix page-table snapshots. All table words are
decoded as PowerPC big-endian 64-bit values.

The library is intended for firmware audit hosts, hypervisor forensic tools,
and CI checks that consume a memory snapshot rather than executing the guest.

## Features

- Big-endian decoding for 16-byte `PATB` entries, 16-byte `PRTB` entries,
  directory entries, and leaf PTEs.
- Two root-descriptor layouts:
  - `PatbFormat::PowerIsa30Packed`: the POWER ISA 3.0 / Linux / QEMU packed
    layout, including the split 5-bit RTS encoding, low-5-bit `RPDS`, and
    `RPDB` mask `0x0FFFFFFFFFFFFF00`.
  - `PatbFormat::Compact44`: the explicit 44-bit root-field audit layout from
    this task: HR at bit 63, RTS at bits 58..62, root address at bits
    8..51, and `RPDS` at bits 0..4.
- `PATB DW1` parsing for `PRTB` base (`0x0FFFFFFFFFFFF000`), `PRTS`
  (`0x1F`), and `PRTB` size `2^(12 + PRTS)` bytes, with the architected
  `PRTS <= 24` limit and 16-byte PID stride.
- Four-level Radix traversal with checks for:
  - valid bit `V`;
  - leaf bit `L`;
  - `NLS >= 5` and `NLS <= remaining untranslated address bits`;
  - next-directory alignment to `2^(NLS + 3)`;
  - LPID-specific physical-memory whitelist containment for tables and pages;
  - leaf `RPN` alignment to the derived page-size mask;
  - 64-bit address addition/wrap checks;
  - configurable W^X rejection of simultaneous write and execute bits;
  - reserved `SW` bit rejection;
  - active-path cycle detection for cross-level pointer back-edges;
  - depth and scan-budget limits.
- `tlbie` transaction coverage checking for LPID/PID context and inclusive
  virtual-address intervals, including partition-wide invalidation and optional
  broadcast-only revocation checks.
- A small deterministic CTest suite covering the required attack and legal
  translation cases.

## Layout

```text
include/radix_audit/endian.hpp      Big-endian load/store helpers
include/radix_audit/types.hpp       Findings, ranges, whitelist, configuration
include/radix_audit/memory.hpp      MemorySource and snapshot implementations
include/radix_audit/tables.hpp      PATB/PRTB and Radix field definitions
include/radix_audit/auditor.hpp     RadixAuditor and translation results
include/radix_audit/tlbie.hpp       TLBIE coverage model and checker
include/radix_audit/radix_audit.hpp Umbrella header
src/                                Library implementation
tests/test_radix_audit.cpp          Zero-dependency test executable
CMakeLists.txt                      Static library and CTest configuration
```

## Build and Test

Requires a C++17 compiler and CMake 3.16 or newer.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The default build enables `-Wall -Wextra -Wpedantic -Wshadow -Wconversion`
and `-Werror` for the library and tests.

To install the static library and headers:

```sh
cmake --install build --prefix "$TMPDIR/radix-audit-install"
```

On macOS toolchains where `/usr/bin/ar` is an unavailable Xcode shim, CMake
automatically falls back to `/Library/Developer/CommandLineTools/usr/bin/ar`
and `ranlib` when those binaries are present.

## Integration Example

```cpp
#include "radix_audit/radix_audit.hpp"

using namespace radix_audit;

int main() {
    MemorySnapshot memory;
    memory.addZeroRegion(0x00010000, 0x1000);  // PATB snapshot
    memory.addZeroRegion(0x00020000, 0x1000);  // PRTB snapshot
    memory.addZeroRegion(0x10000000, 1 << 16); // Root Radix table
    // Write big-endian entries with MemorySnapshot::writeBe64(...).

    PhysicalWhitelist allowed({
        PhysicalRange{0x00000000, 0x80000000, "LPID-7-guest-RAM"}
    });

    AuditConfig config;
    config.enforce_wx = true;
    config.reject_reserved_sw = true;
    // config.table_format = PatbFormat::Compact44; // For the 44-bit profile.

    RadixAuditor auditor(config);
    Report report = auditor.auditPid(
        /*lpid=*/7, /*patb_base=*/0x00010000, /*pid=*/42,
        memory, allowed);

    if (hasErrors(report)) {
        for (const Finding& finding : report) {
            // Log findingCodeName(finding.code), severityName(...), and
            // finding.entry_address / finding.raw_entry.
        }
        return 1;
    }

    TranslationResult translated = auditor.translatePid(
        7, 0x00010000, 42, 0x0000000000001234ULL, memory, allowed);
    if (translated.status == TranslationStatus::Translated) {
        // translated.physical_address is the audited real address.
    }

    tlbie::InvalidationTransaction transaction;
    transaction.partition_revocation = true;
    transaction.affected.push_back({7, 0, true, {0, UINT64_MAX}, true});
    transaction.operations.push_back(
        {7, 0, false, true, true, {0, UINT64_MAX}, true, 12});
    const tlbie::CoverageReport coverage = tlbie::verifyCoverage(transaction);
    return coverage.covered ? 0 : 2;
}
```

For an existing host snapshot buffer, implement `MemorySource::read` and
`MemorySource::containsRange` over the captured physical address space. The
auditor never mutates the snapshot.

## Audit Semantics

The canonical traversal follows the same address-bit accounting as a Radix
walker. The initial RTS decoded width is `address_bits`; the root `RPDS` and
each directory `NLS` consume index bits. For a leaf at a table whose cumulative
index width is `consumed_bits`, the page shift is
`address_bits - consumed_bits`. This yields the standard POWER configurations
such as `13/9/9/9` for 4 KiB pages and `13/9/9/5` for 64 KiB pages when the
initial width is 52.

The whitelist is intentionally LPID-scoped. A table or leaf whose full range
is not contained in the supplied `PhysicalWhitelist` produces an error rather
than being treated as harmless because the pointer is merely readable in the
snapshot.

## Test Coverage

The test binary exercises:

- Big-endian PATB/PRTB field round trips for both supported layouts.
- A legal four-level `13/9/9/9` translation with 4 KiB page and offset.
- Full `auditPid` and `auditPartition` success paths.
- `NLS < 5` and `NLS` exceeding the remaining address width.
- A directory pointer failing `2^(NLS + 3)` alignment.
- A leaf `RPN` outside the LPID physical whitelist and a `PRTB` pointer into
  host memory.
- A two-table cross-level pointer cycle.
- W^X enforcement and host-switch disablement.
- Reserved `SW` bit detection and disablement.
- Complete and partial `tlbie` LPID/PID/VA coverage, wrong-context operations,
  partition-wide invalidation, and non-broadcast revocation.

## Dependencies

The library and tests use only the C++17 standard library and project sources.
There are no third-party runtime or build dependencies.
