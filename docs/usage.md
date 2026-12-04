# ELF64 Static Linking and Relocation Kernel

`elf_linker` is a dependency-free C++17 library for parsing ELF64 relocatable
objects and Unix `ar` archives, resolving symbols, laying out merged sections,
and applying x86-64 relocations to an in-memory image.

## Build and test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests are compiled with `-Wall -Wextra -Wconversion -Werror`
(plus `-Wshadow` in this project).

## Embedding API

```cpp
#include <elf_linker/elf_linker.hpp>

using namespace elf_linker;

LinkInputs inputs;
inputs.objects.push_back({"root.o", object_bytes});
inputs.archives.push_back({"libexample.a", archive_bytes});

LinkOptions options;
options.base_address = 0x400000;

LinkResult image = linkInputs(inputs, options);
// image.image is the contiguous memory image indexed by VA - base_address.
// image.sections contains placed sections and patched section bytes.
// image.symbols contains the resolved global/weak/common symbol table.
```

`parseElf64` and `parseArArchive` are also public and perform explicit bounds
checks. All parser/linker failures throw `elf_linker::ElfLinkError`.

## Implemented semantics

- Strict little-endian ELF64 header, section headers, string tables, symbol
  tables, and `SHT_RELA` tables with overflow and truncation checks.
- `STB_LOCAL` symbols remain local to their input object.
- Strong/weak resolution: strong-strong conflicts fail; strong beats weak;
  first weak wins; strong definitions replace `SHN_COMMON`; multiple common
  symbols merge by maximum size and maximum `st_value` alignment.
- `ar` member scanning extracts only members that satisfy currently unresolved
  global/weak names, with repeated scans for cyclic archive dependencies.
- Input sections are merged into canonical `.text`, `.rodata`, `.data`, and
  `.bss` groups using `sh_addralign`; `SHT_NOBITS` occupies memory but no file
  bytes.
- `SHF_MERGE | SHF_STRINGS` sections are pooled as NUL-terminated strings with
  exact-content deduplication and offset mapping.
- Supported relocations: `R_X86_64_64`, `R_X86_64_PC32`, `R_X86_64_PLT32`,
  `R_X86_64_32`, `R_X86_64_32S`, and `R_X86_64_PC64`. Narrow relocations are
  range-checked before writing; out-of-range values throw instead of truncating.

## Test coverage

`tests/test_elf_linker.cpp` constructs raw ELF64 and `ar` byte streams with
`tests/elf_test_builder.hpp`. It checks parser bounds, strong conflicts, weak
override/first-wins behavior, common merging and override, local isolation,
on-demand archive extraction with a cyclic rescan case, string deduplication,
all required relocation byte patterns, and every narrow relocation overflow
class.
