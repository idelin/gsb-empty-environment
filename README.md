# cab_audit

An embeddable, zero-dependency C++17 static library for offline security
auditing of Microsoft Cabinet (`.cab`) archives. It parses the raw
little-endian `CFHEADER` / `CFFOLDER` / `CFFILE` / `CFDATA` structures and
rejects malicious or malformed images *before* any decompression takes place.
There is no third-party dependency and the MS-CAB `CSUM32` checksum is
implemented from scratch.

## Threat model

The auditor is built for software-update gateways and endpoint anti-malware
engines that must defend against:

- Path traversal / absolute-path extraction (CVE-2021-40444-style writes).
- `CFFILE` logical offset wraparound and overlapping logical ranges.
- Forged or corrupted `CFDATA` checksums.
- Decompression bombs via inflated uncompressed size or compression ratio.
- Leading/trailing polyglot payloads (e.g. hidden ZIP/PE bytes).
- Multi-volume cabinet confusion and metadata/data region overlaps.

## Layout

- `include/cabaudit/cab_audit.h` — public API, status codes, report/config.
- `src/cab_audit.cpp` — strict parser, CSUM32, all security checks.
- `tests/cab_test_builder.h` — in-memory MSCF fixture builder (test only).
- `tests/test_audit.cpp` — unit tests covering benign and hostile layouts.
- `CMakeLists.txt` — static library target and CTest registration.

## Building

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile cleanly with:

```
-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Werror -pedantic
```

## Public API

```cpp
#include "cabaudit/cab_audit.h"

cabaudit::CabAuditConfig config;          // tunable bomb/multi-volume limits
cabaudit::CabReport report =
    cabaudit::auditBuffer(data, size, config);

if (!report) {                           // operator bool: status == Ok
    // report.status, report.detail, report.errorOffset describe the failure.
}

// Direct checksum access for embedding/testing:
uint32_t sum = cabaudit::cfdataChecksum(cbData, cbUncomp, body);
```

`auditBuffer` never allocates output buffers or performs decompression, so it
is safe to run on untrusted input inside a gateway pipeline. The returned
`CabReport` includes per-folder compressed/uncompressed totals, compression
ratios, and every parsed `CFFILE` entry on success.

## Checks performed

1. **CFHEADER (36 bytes) and reserves** — `MSCF` signature, zero reserved
   DWORDs, `cbCabinet` strictly equal to the buffer length (rejects trailing or
   leading polyglot bytes), version `1.3`, non-zero folder/file counts, known
   flag bits, optional `RESERVE_PRESENT` extension sizes, and multi-volume
   (`PREV_CABINET` / `NEXT_CABINET`) rejection. The `CFFOLDER` and `CFFILE`
   tables must stay inside the cabinet and must not overlap.
2. **CFFOLDER / CFDATA chains** — compression type restricted to
   None/MSZIP/Quantum/LZX (with valid Quantum level and LZX window bits);
   every block walked in order with `cbData <= 38912` and
   `cbUncomp <= 32768`; CSUM32 recomputed for every non-zero `csum`; physical
   block intervals must not overlap each other or any metadata region;
   per-folder and aggregate compressed/uncompressed totals plus ratio enforce
   bomb limits.
3. **CFFILE logical ranges and paths** — `iFolder < cFolders`, no 32-bit
   wraparound of `uoffFolderStart + cbFile`, logical ranges inside the folder's
   uncompressed output and mutually non-overlapping, and path validation that
   rejects `..`, leading `\`/`/`, drive letters (`C:`), NTFS ADS colons, and
   control characters. Names are normalized (`/` to `\`, lowercased) to detect
   case-insensitive duplicate-file overwrite confusion.

## CSUM32

Complete 4-byte words are XORed little-endian; a final 1–3 byte fragment is
treated as the most-significant bytes of a word (big-endian tail), exactly as
specified by MS-CAB. The `CFDATA` checksum seeds from the 4-byte
`(cbData, cbUncomp)` prefix and then folds in the data body. A stored checksum
of zero means "not supplied" and is not recomputed.
