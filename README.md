# pe_guard_verify

Zero-dependency C++17 static verification library for Control Flow Guard
(CFG) and eXtended Flow Guard (XFG) metadata inside raw PE32+ images. It is
designed for embedding in terminal admission gateways and Windows image
audit engines: feed it an untrusted byte stream and receive a structured
accept/reject verdict plus machine-readable diagnostics.

## Guarantees

- No external dependencies, no exceptions, no RTTI, no allocation on the
  hot parsing path beyond the returned report.
- Compiles cleanly with
  `clang++ -std=c++17 -Wall -Wextra -Wconversion -Werror`.
- Never dereferences untrusted bytes as native pointers. Every field access
  goes through the bounds-checked `ByteReader`, so truncated or forged
  images cannot cause out-of-bounds reads.
- On-disk layouts are locked with `static_assert` size/offset checks,
  including the `IMAGE_LOAD_CONFIG_DIRECTORY64` offsets
  (`GuardCFFunctionTable` @ `0x80`, `GuardFlags` @ `0x90`,
  `GuardLongJumpTargetTable` @ `0xB0`, `GuardEHContinuationTable` @ `0x108`,
  `GuardXFGCheckFunctionPointer` @ `0x118`,
  `GuardCFSuppressedExportTable` @ `0x150`).

## What is verified

1. **Structural parsing** — DOS/NT signatures, `IMAGE_FILE_HEADER`,
   PE32+ `IMAGE_OPTIONAL_HEADER64`, section table and
   `IMAGE_DIRECTORY_ENTRY_LOAD_CONFIG`. Rejects section virtual/raw
   overlaps, RVA→file-offset mapping failures, load-config truncation and
   size mismatches, and table VAs outside
   `[ImageBase, ImageBase + SizeOfImage)`.
2. **Mitigation bits** — requires `IMAGE_DLLCHARACTERISTICS_GUARD_CF` and,
   by policy, `HIGH_ENTROPY_VA`, `DYNAMIC_BASE` and `NX_COMPAT`.
3. **GuardFlags decoding** — `CF_INSTRUMENTED`, `CF_FUNCTION_TABLE_PRESENT`,
   `CF_LONGJUMP_TABLE_PRESENT`, `EH_CONTINUATION_TABLE_PRESENT`,
   `XFG_ENABLED` and the high-nibble `FUNCTION_TABLE_SIZE_MASK` extra
   stride. Decodes `GuardCFFunctionTable` (GFIDS, including XFG 8/12/16-byte
   elements), `GuardLongJumpTargetTable` and `GuardEHContinuationTable`.
4. **Target classification** — every table RVA must be strictly increasing
   with no duplicates and resolve inside an executable, non-writable
   section. Rejects data-section targets, section holes, import-directory
   targets and hidden in-image RVAs smuggled into XFG stride padding.
5. **Cross checks** — `.pdata` `RUNTIME_FUNCTION` entries and the export
   directory are reconciled against the GFIDS set, and the
   `EXPORT_SUPPRESSION_INFO_PRESENT` / `ENABLE_EXPORT_SUPPRESSION` flags are
   validated against the suppressed-export table pointer.

## Layout

```
include/pe_guard_verify.hpp       Public API, issue codes, report types
include/pe_guard_pe_structs.hpp   On-disk PE structures + ByteReader
src/pe_guard_verify.cpp           Report helpers, issue naming
src/pe_guard_verify_engine.cpp    Parsing and verification pipeline
tests/pe_builder.hpp              Deterministic PE32+ fixture builder
tests/test_guard_verify.cpp       Unit tests (18 cases, 51 assertions)
examples/verify_file.cpp          File-based integration example
```

## Building

CMake (object library; works in toolchains without an archiver):

```sh
cmake -S . -B build/cmake
cmake --build build/cmake
ctest --test-dir build/cmake --output-on-failure
```

Make (direct object-link test path; a static archive target is also
declared for toolchains that ship `ar`):

```sh
make test
```

## Integration

```cpp
#include "pe_guard_verify.hpp"

peguard::VerifyReport report = peguard::verify_pe32_guard(bytes.data(),
                                                          bytes.size());
if (!report.valid) {
    for (const peguard::Issue& issue : report.issues) {
        // issue_code_name(issue.code), issue.rva, issue.message
    }
}
```

`VerifyPolicy` relaxes individual requirements (for example
`require_pdata_in_guard_table`) for graded auditing; defaults match the
strict admission-gateway profile.

## Test coverage

Compliant image, malformed/truncated input, missing mitigation bits,
section overlap, load-config truncation and forged VA, GuardFlags/table
inconsistency, forged XFG stride with a hidden padding target, legitimate
XFG layout, unsorted/duplicate RVAs, writable-section target, section
hole, import-directory target, EH continuation table out-of-bounds,
`.pdata` and export cross checks, export-suppression flag confusion,
entry-point validation and RVA mapping attacks.
