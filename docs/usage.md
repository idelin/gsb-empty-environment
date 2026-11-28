# macho_audit

`macho_audit` is an embeddable, dependency-free C++17 static library that
performs cross-consistency auditing of 64-bit Mach-O images before they are
fed to a disassembler. It targets malicious samples that abuse malformed
ULEB128 streams, forged `LC_FUNCTION_STARTS`, overlapping `LC_DATA_IN_CODE`
islands and FairPlay encryption to hide backdoors or shellcode.

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile with
`-std=c++17 -Wall -Wextra -Wconversion -Werror` and have no third-party
dependencies. Only little-endian 64-bit thin images (`MH_MAGIC_64`) for
`CPU_TYPE_ARM64` and `CPU_TYPE_X86_64` are accepted; fat/universal binaries
and big-endian images are rejected.

## Embedding

```cpp
#include "macho_audit/macho_audit.h"

macho_audit::Report report = macho_audit::audit_file(path);
if (!report.ok()) {
    // refuse admission; report.findings explains every violation
}
for (const auto& finding : report.findings) {
    // finding.severity is Error or Warning
}
```

The same `audit` overload accepts an in-memory byte buffer, which keeps the
auditor usable inside a sandboxed pipeline that never touches the disk.

## Audit coverage

### Layout, LC_MAIN and LC_ENCRYPTION_INFO_64

- Parses `mach_header_64` and every load command with fully bounds-checked
  little-endian readers.
- Verifies segment file and virtual ranges neither overflow 64-bit arithmetic
  nor overlap each other, and stay inside the image.
- Records executable sections carrying `S_ATTR_PURE_INSTRUCTIONS` and/or
  `S_ATTR_SOME_INSTRUCTIONS` inside executable segments.
- Requires `LC_MAIN.entryoff` to resolve inside an executable section; ARM64
  entries must be 4-byte aligned.
- Validates `[cryptoff, cryptoff + cryptsize)` against `__TEXT`; a non-zero
  `cryptid` raises the `ENCRYPTED_NOT_DECRYPTED` warning so the encrypted
  payload is not scanned as plaintext.

### LC_FUNCTION_STARTS and strict ULEB128

- Locates the raw byte stream inside `__LINKEDIT` and validates its range.
- A strict ULEB128 decoder enforces the 10-byte limit, rejects overlong
  (non-minimal) encodings, 64-bit accumulation overflow and truncated streams
  that never terminate with a `0x00` byte.
- Reconstructs function entries by accumulating deltas from `__TEXT.vmaddr`,
  requiring strictly increasing addresses, 4-byte alignment on ARM64, and a
  landing point inside an executable section (never `__DATA`, `__LINKEDIT`
  or a section gap).
- The `LC_MAIN` entry must match a declared function boundary.

### LC_DATA_IN_CODE and hidden code caves

- Parses each 8-byte `data_in_code_entry`, validating `kind` in `1..5`,
  containment in `__TEXT`, ordering and mutual non-overlap.
- Rejects islands that cover any `LC_FUNCTION_STARTS` boundary, blocking the
  "real function disguised as DICE_KIND_DATA" obfuscation.
- Scans executable sections for uncovered, non-padding byte runs that exceed
  the configured threshold. Zero fills and architecture NOP sleds (ARM64
  `0xD503201F`, x86_64 `0x90`) are treated as legitimate padding.

## Finding codes

Every finding carries a stable `code` string (`ENCRYPTED_NOT_DECRYPTED`,
`ULEB128_OVERLONG`, `FUNCTION_START_NOT_EXECUTABLE`,
`DATA_IN_CODE_COVERS_FUNCTION`, `HIDDEN_CODE_GAP`, ...). Use
`Report::has_code` / `Report::find` to drive policy decisions, and
`Options` to relax individual checks or tune the hidden-gap threshold.
