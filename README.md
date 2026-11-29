# APEI Static Security Verifier (`apei_audit`)

An embeddable, dependency-free C++17 static library that performs static
security verification of ACPI Platform Error Interface (APEI) table snapshots:
`BERT`, `HEST` and `EINJ`. It is intended for bare-metal firmware governance
platforms and cloud secure-boot audit engines that must validate firmware
tables before they are allowed into the OS.

The verifier never allocates through exceptions across its API and only relies
on the C++17 standard library.

## Threat model

The library blocks the following firmware-table attack classes:

- `EINJ` `WRITE_REGISTER` / `WRITE_REGISTER_VALUE` instructions that build an
  arbitrary physical-memory or SMRAM write primitive at OS runtime.
- `BERT` / GHES error-region pointers that escape into ordinary system RAM,
  SMRAM/TPM/controller MMIO or unmapped holes and could overwrite kernel data.
- Integer wrap-around in the 20-byte Generic Error Status Block that would
  drive an in-kernel APEI parser into out-of-bounds reads.
- Tampered table bytes or hidden trailing bytes via the ACPI 8-bit checksum
  and exact `Length`/buffer-size equality.

## Public interface

Everything lives in the `apei::` namespace, declared in
[`include/apei_audit/apei_audit.h`](include/apei_audit/apei_audit.h):

- `acpi_checksum(span)` — unsigned 8-bit additive checksum over every byte.
- `audit_bert(...)`, `audit_hest(...)`, `audit_einj(...)` — per-table audits.
- `audit_apei(TableSet, PlatformMap, AuditPolicy)` — combined audit that also
  enforces pairwise zero-overlap isolation between all error buffers and the
  protected physical regions.
- `audit_generic_error_status_block(...)` — GESB header / data / raw-data
  wrap-around checks against the containing error-region length.

Inputs are passed as `apei::Span<const uint8_t>` (a local C++17 replacement
for `std::span`). Each call returns an `AuditResult` containing typed
`Finding` objects (`Severity`, `FindingCode`, table name, message, offset).

## What is verified

### Common ACPI header and checksum

- 36-byte header presence and 4-byte signature match.
- `uint32_le Length >= 36`, exactly equal to the snapshot byte count, with
  32/64-bit arithmetic overflow checks (no hidden or truncated bytes).
- Whole-table unsigned 8-bit sum must equal `0 mod 256`.

### BERT

- Fixed 48-byte layout: `BootErrorRegionLength` (u32 LE) +
  `BootErrorRegion` (u64 LE physical address).
- The region must be fully contained in `ACPI_NVS` or `Reserved` memory.

### HEST

- 40-byte header carrying `ErrorSourceCount`.
- Variable-length descriptors for IA-32 MCE (0), Corrected MC (1), NMI (2),
  GHES (9) and GHESv2 (10). Descriptor `Type`/`Length` headers drive parsing;
  unsupported types and truncated or undersized descriptors are rejected and
  the descriptors must consume the table exactly.
- GHES/GHESv2 `ErrorStatusAddress`, `ReadAckRegister` and the GHESv2 data
  queue are parsed as 12-byte GAS structures and checked for safe placement.

### EINJ

- 48-byte header: `HeaderSize == 48`, `InjectionFlags`, `Reserved[3] == 0`,
  `InjectionEntryCount`, with `48 + count * entry_size == Length`.
- Compact 32-byte entries (default audit profile) and ACPI 6.x 40-byte entries
  with an explicit 64-bit `Mask` are both supported via
  `AuditPolicy::einj_entry_size`.
- Write instructions (`WRITE_REGISTER = 2`, `WRITE_REGISTER_VALUE = 3`) are
  authorized only against the firmware register whitelist. Writes into
  `E820_RAM`, SMRAM/TSEG, TPM CRB, security-controller MMIO, non-whitelisted
  I/O/PCI/PCC registers or unmapped holes are rejected.
- The production default (`allow_error_injection = false`) blocks privileged
  `SET_ERROR_TYPE_WITH_ADDRESS` / `EXECUTE_OPERATION` actions and high-risk
  memory / PCIe error-type requests.

### Generic Address Structure (GAS)

- Known `AddressSpaceID` (SystemMemory 0, SystemIO 1, PCIConfig 2, PCC 10).
- `AccessSize` in `1..4`, byte-aligned `BitWidth`/`BitOffset` within 64 bits.
- Natural access alignment, 64-bit no-wrap access range and address-space
  boundaries (16-bit I/O space, 32-bit PCI config space).

### Generic Error Status Block

- 20-byte header with `ErrorSeverity <= 3`.
- `20 + DataLength <= region_length`.
- `RawDataOffset == 0` (then `RawDataLength` must be zero), otherwise
  `RawDataOffset >= 20 + DataLength` and
  `RawDataOffset + RawDataLength <= region_length`, with explicit overflow
  checks so no data-area overlap or wrap-around is possible.

## Building

The project compiles cleanly under
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror`.

CMake (produces `libapei_audit.a` plus the test binary):

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

On hosts whose `/usr/bin/ar` shim is unavailable (no active Xcode selection),
point CMake at the real Command Line Tools archiver:

```sh
cmake -S . -B build \
  -DCMAKE_AR=/Library/Developer/CommandLineTools/usr/bin/ar \
  -DCMAKE_RANLIB=/Library/Developer/CommandLineTools/usr/bin/ranlib
```

Makefile fallback (uses only `clang++`, no archiver shim):

```sh
make test
```

## Embedding

Add `include/` to the include path and link `libapei_audit.a`. Construct a
`PlatformMap` describing E820/UEFI memory, protected regions and the firmware
register whitelist, then call the audit entry points and inspect
`AuditResult::ok()` / `AuditResult::findings`.

## Layout note

This verifier implements the fixed-size audit profile stated in its
requirements (48-byte BERT, 40-byte HEST header, 32-byte compact EINJ
entries). Wire offsets are centralized as named constants in the public header
so a platform can adapt them if a different ACPI revision profile is needed.
