# elf_guard

`elf_guard` is a dependency-free C++17 static library for pre-load integrity
auditing of untrusted little-endian ELF64 executables and shared objects. It
validates the ELF layout, `.eh_frame` CIE/FDE metadata, and `.gnu.hash` symbol
lookup tables without dereferencing any address supplied by the image.

## API

```cpp
#include "elf_guard.hpp"

std::vector<std::uint8_t> image = /* untrusted ELF64 bytes */;
elf_guard::AuditReport report = elf_guard::audit_elf64(image);

if (!report.ok()) {
    for (const auto& error : report.errors) {
        // error.code, error.offset, error.message
    }
}
```

The `std::uint8_t*`/size overload is available when the caller already owns a
file mapping. The report contains all detected integrity failures plus counts
for parsed program headers, sections, CIEs, FDEs, and GNU hash symbols.

## Checks

- ELF64 magic, class, data encoding, header version, `ET_EXEC`/`ET_DYN`.
- Program/section table and section-data file bounds with overflow-safe 64-bit
  arithmetic.
- `PT_LOAD`, `PT_DYNAMIC`, and `PT_GNU_EH_FRAME` file/virtual ranges, segment
  alignment/congruence, executable `PT_LOAD` coverage, and allocated-section
  VMA/file mapping.
- Required `.eh_frame`, `.gnu.hash`, `.dynsym`, and `.dynstr` sections.
- `.eh_frame` records with 32-bit and `0xffffffff` 64-bit lengths, zero
  terminators, exact backward CIE references, versions 1/3, and `z`/`L`/`P`/
  `R`/`S` augmentation fields, including bounded FDE augmentation data and
  LSDA pointers.
- `absptr`, `udata2/4/8`, and `sdata2/4/8` DWARF pointer formats with
  `absptr`, `pcrel`, and `datarel` applications. For `.eh_frame`, the
  `datarel` base is `PT_GNU_EH_FRAME`'s virtual address (falling back to the
  `.eh_frame` section address if no such segment exists).
- FDE PC ranges that are non-empty, non-wrapping, fully covered by one
  executable `PT_LOAD`, and non-overlapping.
- CIE/FDE `DW_CFA_*` operand and expression lengths within each record.
- `.gnu.hash` Bloom size/power-of-two, array layout, `symoffset`, bucket
  ranges, unique chain ownership, LSB termination, symbol bucket membership,
  GNU DJB hashes, and both Bloom bits.

Malformed or unsupported pointer encodings, records, and hash layouts are
rejected rather than interpreted.

## Build and test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile with:

```sh
-std=c++17 -Wall -Wextra -Wconversion -Werror
```

The tests build a synthetic ELF64 image containing a `zPLRS` CIE, pcrel FDEs,
LSDA-bearing FDE augmentation data, dynamic symbols, and a complete GNU hash
table. They cover full valid parsing, 64-bit CFI record lengths, datarel FDE
pointers, wrong/forward/FDE-target CIE references, non-executable and
overlapping FDE PCs, truncated CFI, unknown pointer encodings,
unterminated/overlapping GNU hash chains, out-of-range buckets, DJB hash
mismatches, Bloom mismatches, invalid Bloom sizing, and CFI record bounds.
