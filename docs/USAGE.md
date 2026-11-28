# ehframe_safety

Dependency-free C++17 static analyzer for untrusted ELF64 `.eh_frame`
sections. It is designed for embedding in exception-handling / binary-safety
engines that must reject "Weird Machine" style malformed CIE/FDE records before
they reach a conventional unwinder such as `libgcc`.

## What it verifies

1. **Strict CIE/FDE record parsing**
   - Record stream parsed sequentially until the `length == 0` terminator.
   - Both 32-bit lengths and the `0xffffffff` DWARF64 extended length; records
     crossing the section boundary or leaving unconsumed bytes are rejected.
   - `CIE_id == 0` distinguishes a CIE from an FDE. For an FDE the back
     reference is recomputed as `CIE_pointer field offset - CIE_id` and must hit
     the start offset of an already parsed, valid CIE. Pointers into arbitrary
     data, into an FDE, or underflowing the section are rejected.
   - CIE `version` (1 or 3), `augmentation` (`z`, `R`, `L`, `P`, `S` with
     their augmentation data in flag order), `code_alignment_factor`
     (ULEB128), `data_alignment_factor` (SLEB128) and
     `return_address_register`. Unknown flags and reserved/illegal
     `DW_EH_PE_*` encoding combinations (including statically unresolvable
     `DW_EH_PE_indirect`) are rejected.

2. **FDE code-range validation**
   - `PC_begin` and `PC_range` decoded with the owning CIE's `R` encoding.
   - `PC_begin + PC_range` is checked for 64-bit wrap-around.
   - Every interval must lie fully inside a caller-supplied executable
     (`.text`) virtual-address range.
   - All non-zero FDE intervals are checked pairwise for overlap. Adjacent and
     zero-length ranges are allowed.

3. **DW_CFA static state-machine verification**
   - Primary opcodes `advance_loc` / `offset` / `restore` (high two bits) and
     the extended opcodes `nop`, `set_loc`, `advance_loc1/2/4`, `def_cfa*`,
     `offset_extended*`, `register`, `remember_state` / `restore_state`,
     `expression` / `val_expression` / `def_cfa_expression`, plus the GNU and
     AArch64 vendor opcodes.
   - Register numbers bounded per architecture (x86-64 `0..16`, AArch64
     `0..95`).
   - `remember_state` / `restore_state` checked for underflow, overflow and
     end-of-record balance.
   - Expression policy: by default every `DW_CFA_*expression` is blocked. With
     `allow_whitelisted_expressions` only branch-free, memory-free `DW_OP`
     sequences on a bounded evaluation stack are accepted; backward
     `DW_OP_skip`/`DW_OP_bra` targets and non-whitelisted opcodes are rejected.
   - Every instruction stream must consume exactly its record body; truncated
     operands and trailing junk are errors.

## Integration

```cpp
#include "ehframe_safety/ehframe_safety.h"

ehframe_safety::Options options;
options.architecture = ehframe_safety::Architecture::kX86_64;
options.executable_ranges = {{0x400000, 0x500000}};

ehframe_safety::Report report =
    ehframe_safety::AnalyzeEhFrame(section_bytes, section_size, options);
if (!report) {
    // report.error.code / .offset / .message describe the rejection.
}
```

The analyzer never throws across its public boundary and does not retain the
section pointer after `AnalyzeEhFrame` returns.

## Build and test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

Both the static library and the test binary compile with
`-std=c++17 -Wall -Wextra -Wconversion -Werror` (and remain clean under the
additional `-Wshadow -Wpedantic`). There are no third-party dependencies.
