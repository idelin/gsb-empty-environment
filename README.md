# ELF64 Linker Kernel

Dependency-free C++17 library for ELF64 relocatable objects, Unix `ar`
archives, symbol resolution, section merging/layout, string pooling, and
x86-64 relocation application.

## Quick start

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The test executable constructs raw ELF64 and `ar` byte streams and runs 170
checks covering parser bounds and extended archive names, symbol conflicts,
weak/common resolution, archive extraction
and cyclic rescans, string deduplication, relocation byte patterns, and
overflow rejection.

## Library API

```cpp
#include <elf_linker/elf_linker.hpp>

elf_linker::LinkInputs inputs;
inputs.objects.push_back({"root.o", object_bytes});
inputs.archives.push_back({"lib.a", archive_bytes});

elf_linker::LinkOptions options;
options.base_address = 0x400000;

elf_linker::LinkResult image = elf_linker::linkInputs(inputs, options);
```

`image.image` is the contiguous memory image; `image.sections` contains placed
section metadata and patched bytes; `image.symbols` contains resolved global,
weak, and common symbols.

See [`docs/usage.md`](docs/usage.md) for the complete semantics and API notes.

## Layout

- `include/elf_linker/elf_linker.hpp`: public embeddable API.
- `src/elf_parser.cpp`: strict ELF64 parsing and bounds validation.
- `src/archive_parser.cpp`: GNU/BSD-style `ar` member parsing.
- `src/linker.cpp`: resolution, archive extraction, layout, pooling, and
  relocations.
- `tests/elf_test_builder.hpp`: raw ELF/ar stream builder.
- `tests/test_elf_linker.cpp`: requirement-level byte and behavior tests.
