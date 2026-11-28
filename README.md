# ACPI/AML Firmware Security Auditor

`acpi_audit` is a dependency-free C++17 static library for validating the
firmware ACPI table chain before AML is handed to an ACPI interpreter. It
performs structural parsing and security auditing; it never executes AML.

## Coverage

- RSDP v2 magic, 20-byte checksum, 36-byte checksum, revision, length, and
  XSDT address validation.
- XSDT signature, 36-byte header, 8-byte entry alignment, full-table
  checksum, and bounded traversal of all referenced tables.
- Standard ACPI table header, checksum, length, and duplicate-DSDT checks.
- Strict AML `PkgLength` decoding for 1-4 byte encodings, including reserved
  lead-byte bits, truncation, and parent/table boundary enforcement.
- Namespace-aware parsing of `Scope`, `Device`, `Method`, `Name`, `Field`,
  and `OperationRegion`, with bounded recursion depth.
- `NameSeg`, `DualNamePath`, `MultiNamePath`, root (`\`), and parent (`^`)
  prefix handling.
- Constant `OperationRegion` operands using `Zero`, `One`, `Byte`, `Word`,
  `DWord`, and `QWord` encodings.
- SystemMemory 64-bit wrap/overlap detection against host-protected ranges.
- SystemIO overlap detection against denied port ranges and 16-bit range
  validation.
- Conservative detection of `LoadTable` (`5B 1F`) and `Load` (`5B 20`) with
  exact-offset, table-signature, or target-path authorization.

## Build

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --parallel
ctest --test-dir build --output-on-failure
```

The library target is `acpi_audit` (alias `acpi_audit::acpi_audit`). Public
headers live under `include/`.

All library and test code is built with:

```text
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

## API

```cpp
#include <acpi_audit.hpp>

acpi_audit::AuditPolicy policy = acpi_audit::AuditPolicy::host_baseline();
policy.protected_physical_ranges.push_back(
    acpi_audit::AddressRange{"hypervisor", 0x0000000100000000ULL, 0x200000ULL});
policy.denied_io_port_ranges.push_back(
    acpi_audit::AddressRange{"platform-secret-ports", 0x1000U, 0x10U});

acpi_audit::MemoryReader reader =
    [](std::uint64_t address, void* buffer, std::size_t length) {
      // Copy exactly `length` bytes from physical address `address`.
      // Return false if the range is not mapped or is not readable.
      return read_physical_memory(address, buffer, length);
    };

const acpi_audit::AuditReport report =
    acpi_audit::audit_firmware(rsdp_bytes, rsdp_size, reader, policy);

if (!report.safe()) {
  for (const auto& finding : report.findings) {
    log(acpi_audit::to_string(finding.code), finding.message);
  }
}
```

The convenience audit functions default to `AuditPolicy::host_baseline()`,
which adds a conservative low-memory range and common legacy port ranges.
Callers should still append kernel text, SMRAM/TSEG, hypervisor, and
platform-specific ranges. `AuditPolicy{}` starts with no protected ranges or
denied ports. Ranges are half-open: `[base, base + length)`.

`AuditReport::safe()` returns true only when no `Severity::Error` finding is
present. Warnings can be used when nonconstant region operands are explicitly
allowed with `AuditPolicy::reject_nonconstant_region_operands = false`, but
such regions cannot be proven safe by this static audit.

Dynamic loads are denied by default. They can be authorized by exact
`(table signature, table address, AML offset)`, by a `LoadTable` signature,
or by a `Load` target path.

## Tests

The test executable builds synthetic firmware images and covers:

- valid RSDP v2 + XSDT + DSDT/SSDT/FACP/MCFG/TPM2 traversal;
- all `PkgLength` encoding widths and boundary values;
- RSDP, XSDT, and child-table checksum tampering;
- misaligned XSDT payloads and oversized table lengths;
- PkgLength truncation, reserved bits, and parent-boundary escapes;
- excessive namespace nesting;
- all constant integer operand encodings used by `OperationRegion`;
- SystemMemory overlap/wrap, restricted SystemIO, and port overflow;
- Load and LoadTable hidden inside a nested `Method`, including whitelisted
  and unauthorized forms.
