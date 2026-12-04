# emf_audit — Offline MS-EMF Static Detection Library

`emf_audit` is a zero-external-dependency C++17 static analysis library for
raw Windows Enhanced Metafile (MS-EMF) byte streams. It is designed to be
embedded in document threat-analysis hosts (document sandboxes, office
gateways) that inspect EMF records before any GDI playback.

The parser is total and memory-safe: every read is bounds checked, all
offset/size arithmetic is evaluated in 64-bit with overflow checks, and the
record walker always advances (a malformed `iSize` can never cause an infinite
loop or an out-of-bounds read). Malicious input produces a structured
`Report` instead of undefined behavior.

## Deliverables

- `include/emf_audit/emf_audit.hpp` — public API, report model, MS-EMF constants.
- `src/emf_audit.cpp` — parser, traversal engine, handle-table engine, DIB and
  polygon auditors, text/JSON report serialization.
- `tools/emf_audit_cli.cpp` — optional command-line scanner over a file.
- `tests/test_emf_audit.cpp` + `tests/emf_builder.hpp` — self-contained unit
  tests (no third-party framework) and a little-endian EMF fixture builder.
- `CMakeLists.txt` — builds the `emf_audit` static library, the CLI and the
  CTest suite.

## Build and test

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure

# Optional CLI
./build/emf_audit_cli <file.emf>          # human-readable report
./build/emf_audit_cli <file.emf> --json  # machine-readable JSON
```

The CLI exits `0` when no `Error`/`Critical` finding is present, `1` when
threats are reported, and `2` for usage/file-read errors.

On headless macOS sandboxes where `/usr/bin/ar` is an `xcode-select` shim,
CMake automatically pins `CMAKE_AR`/`CMAKE_RANLIB` to the archiver shipped
next to the detected compiler (the real Command Line Tools toolchain). This
fallback is Apple-only and is a no-op on normal toolchains and other OSes.

## Embedding

```cpp
#include "emf_audit/emf_audit.hpp"

#include <cstdint>
#include <vector>

void inspect(const std::vector<std::uint8_t>& emf_bytes) {
    emf_audit::Report report = emf_audit::audit_emf(emf_bytes);

    if (report.has_threats()) {           // Error/Critical findings
        for (const emf_audit::Finding& f : report.findings) {
            // f.code, f.severity, f.record_offset, f.record_type,
            // f.record_index, f.value_a, f.value_b, f.message
        }
        // report.to_text() / report.to_json() for logging or gateway output.
    }
}
```

A host can also consume the library via CMake:

```cmake
add_subdirectory(path/to/emf-audit)
target_link_libraries(my_host PRIVATE PairWise::emf_audit)
```

`audit_emf_file(path)` is a convenience wrapper that reads a file and returns
a `FileReadError` finding on failure.

## Audit layers and checks

### 1. Header and stream traversal

- First record must be `EMR_HEADER` (`Type == 0x00000001`).
- `dSignature == 0x464D4520` (`" EMF"` as a little-endian DWORD).
- `nVersion == 0x00010000`.
- `nBytes <= input.size()`, header `iSize >= 88` and 4-byte aligned.
- Walks records until `EMR_EOF` (`0x0000000E`). For every record:
  `iSize >= 8`, `iSize % 4 == 0`, and `offset + iSize <= nBytes` with
  overflow-safe arithmetic.
- Total traversed record count (header and EOF included) must match
  `EMR_HEADER.nRecords`.
- The EOF trailing `nSizeLast` (last DWORD of the EOF record) must equal the
  EOF record `iSize`, per `[MS-EMF] EMR_EOF`.
- Detects unterminated streams (missing EOF) and truncated/out-of-range
  records; reports byte consumption mismatches and trailing bytes.

### 2. GDI handle-table engine

- Allocates a bounded slot table of `nHandles` entries (a `WORD`, so at most
  65535). Slot `0` is reserved; valid indices are `1 .. nHandles-1`.
- Tracks the object-creation records that carry `ihObject` at offset 8:
  `EMR_CREATEPEN`, `EMR_CREATEBRUSHINDIRECT`, `EMR_CREATEPALETTE`,
  `EMR_EXTCREATEFONTINDIRECTW`, `EMR_CREATEMONOBRUSH`,
  `EMR_CREATEDIBPATTERNBRUSHPT`, `EMR_EXTCREATEPEN`.
- Audits `EMR_SELECTOBJECT` and `EMR_DELETEOBJECT`. The stock-object high bit
  `0x80000000` is recognized on `EMR_SELECTOBJECT` and excluded from table
  bounds.
- Emits:
  - `HandleIndexOutOfRange` for `ihObject == 0` or `ihObject >= nHandles`
    (covers a forged `nHandles == 0` with a high index);
  - `HandleSlotOverwrite` when a creation record reuses a live,
    never-deleted slot;
  - `HandleUseAfterFree` (Critical) when a deleted slot is selected again;
  - `HandleSelectUncreated`, `HandleDeleteUncreated`,
    `HandleDoubleDelete` for lifecycle anomalies.
- Recreating a slot after `EMR_DELETEOBJECT` is allowed (normal recycling).

### 3. DIB and polygon geometry

- Audits `EMR_STRETCHDIBITS` (locators at record offsets 60/64/68/72, fixed
  prefix 80), `EMR_SETDIBITSTODEVICE` (48/52/56/60, prefix 68) and
  `EMR_BITBLT` (84/88/92/96, prefix 100).
- Validates that `offBmiSrc/cbBmiSrc` and `offBitsSrc/cbBitsSrc` ranges lie
  inside the record and that `cbBmiSrc >= 40` so a `BITMAPINFOHEADER` is
  readable.
- Computes the DWORD-aligned scanline stride
  `stride = ((biWidth * biBitCount + 31) / 32) * 4` and
  `stride * abs(biHeight)` using checked 64-bit arithmetic, flagging any
  32-bit multiplication overflow (`DibStrideOverflow`, Critical) and any
  required byte count greater than `cbBitsSrc` (`DibStrideExceedsBits`).
  This directly models the classic `biWidth * biBitCount` 32-bit wrap that
  produces an undersized scanline allocation.
- Audits `EMR_POLYPOLYGON` (POINTL, 8 bytes/vertex) and
  `EMR_POLYPOLYGON16` (POINTS, 4 bytes/vertex): checks
  `cptTotal * pointSize` for overflow, verifies the point/count arrays fit the
  record (`PolyDataTruncated`), and checks the sum of `acpt` equals
  `cptTotal`.

## Finding codes

Codes are stable identifiers exposed as `emf_audit::Report::code_name`.
Severities are `INFO`, `WARN`, `ERROR`, `CRITICAL`; `Report::has_threats()`
is true for `ERROR`/`CRITICAL`.

| Area | Codes |
| --- | --- |
| Input/header/stream | `InputEmpty`, `InputTooShort`, `FirstRecordNotHeader`, `BadSignature`, `BadVersion`, `HeaderSizeTooSmall`, `HeaderTruncated`, `HeaderBytesExceedsInput`, `HeaderNHandlesZero`, `RecordSizeTooSmall`, `RecordSizeNotAligned`, `RecordExceedsNBytes`, `TruncatedRecord`, `RecordPayloadTooShort`, `UnterminatedStream`, `RecordCountMismatch`, `EofSizeLastMismatch`, `ConsumedBytesMismatch`, `TrailingInputBytes`, `FileReadError` |
| Handles | `HandleIndexOutOfRange`, `HandleSlotOverwrite`, `HandleUseAfterFree`, `HandleSelectUncreated`, `HandleDeleteUncreated`, `HandleDoubleDelete` |
| DIB | `DibRangeOutOfRecord`, `DibHeaderTooSmall`, `DibStrideOverflow`, `DibStrideExceedsBits`, `DibDimensionInvalid` |
| Polygon | `PolyPointCountOverflow`, `PolyDataTruncated`, `PolyCountMismatch` |

## Test coverage

The suite (`emf_audit_tests`, registered with CTest) builds deterministic
in-memory EMF fixtures and covers the required scenarios plus edge cases:

- A fully coherent benign EMF (header + create/select/stock/delete lifecycle
  + `EMR_STRETCHDIBITS` + `EMR_POLYPOLYGON` + EOF) must produce zero findings.
- Header corruption: empty/short input, wrong first type/signature/version,
  `nBytes` overrun, header `iSize < 88` and misaligned.
- Record size defects: non-4-aligned `iSize`, `iSize < 8` (walker terminates),
  declared extent beyond `nBytes`/input, missing `EMR_EOF`, `nRecords`
  mismatch, bad `nSizeLast`.
- Handle attacks: `ihObject == 0` / `>= nHandles`, `nHandles == 0` with a high
  index, slot overwrite of a live object, post-delete select (UAF),
  uncreated select/delete, double delete, stock-object filtering, and
  create-after-delete recycling.
- DIB attacks: `biWidth * biBitCount` 32-bit overflow,
  `stride * |biHeight|` overflow, offsets/lengths outside the record,
  `cbBitsSrc` shorter than the computed stride, `cbBmiSrc` too small, and
  overflow through `EMR_SETDIBITSTODEVICE` and `EMR_BITBLT` layouts.
- Polygon attacks: `cptTotal * 8` overflow, truncated vertex/count arrays,
  `acpt`/`cptTotal` mismatch, and a valid `EMR_POLYPOLYGON16`.
- Deterministic garbage / inflated-size inputs confirm the auditor never
  crashes or loops.

## Scope and limitations

- This is a static structural audit; it does not emulate GDI rendering or
  validate every EMF record type. It focuses on the record classes and
  corruption primitives called out in the threat model.
- Offsets in DIB records are interpreted as relative to the start of the EMR
  record, as specified by [MS-EMF].
- The library targets raw EMF (not EMF+ records or compressed EMZ containers);
  callers should decompress/unwrap those before calling `audit_emf`.
