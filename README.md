# BEAM Payload Audit Library

`beam_audit` is a dependency-free C++17 library for offline security review of
Erlang/OTP `.beam` modules before dynamic hot loading. It parses the IFF
container and BEAM tables, decodes the compact instruction stream, builds
function/label control-flow graphs, and checks frame-depth and register/call
bounds without executing BEAM bytecode.

## Capabilities

- Big-endian `FOR1`/size/`BEAM` header validation and four-byte chunk alignment.
- Chunk inventory and bounds checks for `AtU8`, `Atom`, `Code`, `StrT`,
  `ImpT`, `ExpT`, and `LitT`.
- Rejection of truncated chunk headers/payloads, alignment padding past EOF,
  32-bit aligned-length overflow, missing required core chunks, and duplicate
  conflicting `Code` chunks.
- Strict `AtU8`/`Atom` atom-table parsing: count, one-byte legacy lengths,
  UTF-8 validation, exact table consumption, and OTP 28+ negative-count plus
  compact variable-length atom lengths.
- `Code` header parsing for sub-size, instruction-set version, max opcode,
  label count, and function count.
- BEAM compact term decoding using the low-three-bit tag and the layered
  variable-length integer forms used by `beam_asm`.
- Linear instruction disassembly with operand terms and source/file offsets.
- Function grouping via `label`/`func_info`, label tables, basic-block graphs,
  branch/fail/export target validation, and cross-function jump detection.
- Path-sensitive stack-depth tracking for `allocate`, `allocate_zero`,
  `deallocate`, and `trim`; merge-depth conflict detection and Y-register slot
  bounds checks.
- `call_ext`/`call_ext_last` `ImpT` slot validation.
- Structured `AuditReport` diagnostics plus text and disassembly renderers and
  a small CLI.

The library is intentionally conservative: an unsupported opcode or malformed
compact operand produces an error and stops decoding that stream instead of
guessing instruction boundaries.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The default build creates:

- `libbeam_audit.a`: embeddable static library and public headers in
  `include/beam_audit/`.
- `beam_audit_tests`: zero-dependency unit tests.
- `beam_audit_cli`: offline file auditor.

CLI examples:

```sh
./build/beam_audit_cli /path/to/module.beam
./build/beam_audit_cli --disasm /path/to/module.beam
```

The CLI exits `0` when no error-severity diagnostic is present and `1`
otherwise.

On minimal macOS command-line environments where `/usr/bin/ar` is an
`xcode-select` shim and the active developer directory is unavailable, the
CMake configuration prefers
`/Library/Developer/CommandLineTools/usr/bin/ar` when that binary exists.

## Embedding API

```cpp
#include <beam_audit/beam_audit.hpp>

int main() {
    beam_audit::AuditOptions options;
    beam_audit::AuditReport report = beam_audit::audit_file("module.beam", options);

    for (const beam_audit::Diagnostic& diagnostic : report.diagnostics) {
        std::cerr << beam_audit::diagnostic_text(diagnostic) << '\n';
    }

    if (!report.clean()) {
        return 1;
    }

    for (const beam_audit::Instruction& instruction : report.instructions) {
        // instruction.opcode, instruction.mnemonic, instruction.operands,
        // instruction.code_offset, instruction.file_offset, ...
    }
}
```

`audit_bytes()` and `audit_vector()` accept an in-memory payload. All parsing
is bounded by the supplied buffer; the audit pipeline catches format errors and
returns them as diagnostics rather than throwing through the public audit API.

Useful report fields:

- `chunks`: IFF chunk offsets, declared sizes, and padding.
- `atoms`: one-based atom names; index zero is unused.
- `imports`, `exports`: decoded `ImpT`/`ExpT` rows.
- `code`: decoded `Code` header and bytecode range.
- `instructions`: ordered disassembly.
- `functions`, `labels`, `blocks`: recovered function/label/CFG structures.
- `diagnostics`: stable machine-readable codes such as
  `CHUNK_DATA_TRUNCATED`, `ATOM_INVALID_UTF8`,
  `CODE_COMPACT_ENCODING_TRUNCATED`, `CONTROL_LABEL_UNDEFINED`,
  `CROSS_FUNCTION_LABEL_JUMP`, `STACK_DEPTH_MERGE_CONFLICT`,
  `Y_REGISTER_OUT_OF_ALLOCATED_FRAME`, and
  `CALL_EXT_IMPORT_OUT_OF_RANGE`.

## Test Coverage

`tests/test_main.cpp` and `tests/beam_builder.hpp` generate deterministic
BEAM fixtures without Erlang or third-party dependencies. The CTest suite
covers:

- A legal AtU8/Code/StrT/ImpT/ExpT/LitT module with labels, allocation, Y
  access, external call, deallocation, and return.
- FOR1/chunk truncation and alignment-padding overflow.
- Legacy AtU8 and OTP 28-style negative-count/compact-length atom tables,
  including a multi-byte UTF-8 atom length.
- Compact integer tiers and truncated variable-length operands.
- Undefined export/branch labels and cross-function `jump`.
- Different stack depths converging at one label and an out-of-range Y index.
- Out-of-range `call_ext` import slots, missing core chunks, and duplicate
  conflicting `Code` chunks.

The same tests were also run under Clang AddressSanitizer and
UndefinedBehaviorSanitizer.

## Scope

This is a static loader-facing audit library, not a BEAM emulator or a complete
verifier for every historical/new opcode specialization. The decoder contains
the stable core transport opcode table and a compact-term-driven boundary for
supported instructions; unknown opcodes are reported safely. The stack analysis
uses path-sensitive integer frame-depth states and is designed to catch
malformed merge/frame patterns that would be dangerous during loading or
scheduling, rather than proving full Erlang type or runtime semantics.
