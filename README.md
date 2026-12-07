# SQLite Static Guard

Zero-dependency C++17 static detector for malformed SQLite 3 images. The library parses
and validates a database before a database engine opens it. All traversal is iterative,
all offsets are bounds-checked, and no recursive B-tree/chain walk is used.

## Build and Test

```sh
cmake -S . -B build
cmake --build build --parallel
ctest --test-dir build --output-on-failure
./build/sqlite_guard_scan path/to/database.db
```

The CMake target `sqlite_guard` is a static library with a public header at
`include/sqlite_guard/sqlite_guard.hpp`. The test executable uses only the standard
library and the guard itself.

## API

```cpp
#include "sqlite_guard/sqlite_guard.hpp"

const sqlite_guard::Report report = sqlite_guard::scan_file("sample.db");
if (!report.safe) {
    for (const sqlite_guard::Issue& issue : report.issues) {
        // issue.code, issue.code_name, issue.page, issue.offset, issue.message
    }
}
```

`sqlite_guard::scan(const std::vector<std::uint8_t>&)` and
`sqlite_guard::scan(const std::uint8_t*, std::size_t)` accept an in-memory image.
`sqlite_guard::read_varint` exposes the SQLite 1–9 byte big-endian variable integer
decoder, and `sqlite_guard::payload_split` exposes the canonical local/overflow split.

## Coverage

- 100-byte SQLite header: magic, encoded page size (`1` means 65536), power-of-two
  page sizes from 512 through 32768 plus 65536, reserved bytes, usable size, declared
  page count, freelist trunk/count, schema and encoding fields.
- B-tree page types `0x02`, `0x05`, `0x0A`, and `0x0D`; 8/12-byte headers; cell
  pointer arrays; SQLite varints including the 9-byte form whose final byte uses all
  eight bits.
- Page 1 `sqlite_master` record decoding and automatic table/index root discovery.
- Iterative table/index B-tree traversal with child-pointer cycle detection, parent
  and child type-family checks, root checks, and reachability checks.
- Freelist trunk chains, trunk cycles, leaf-page arrays, count consistency, and
  duplicate free-page references.
- Overflow-page chains with cycle detection, invalid pages, shared chain pages, and
  exact chain-page count checks against declared payload length.
- Child-page and overflow-page alias injection across pages.
- Per-page interval checks for the file header on page 1, B-tree header, cell pointer
  array, cell bodies, and freeblock chains: overlap, ordering, duplicate pointers,
  truncation, and crossing `usable_size`.
- `cell_content_area == 0` decoded as 65536, including the 65536-byte page boundary.
- Canonical payload split formulas for table leaf and index leaf/interior cells,
  including the `(U - 12) * 32 / 255 - 23` minimum-local term, index
  `(U - 12) * 64 / 255 - 23` threshold, modulo split, overflow capacity `U - 4`,
  checked length arithmetic, and truncation/overflow rejection.

The unit suite constructs legal table/index databases, reserved-byte and 65536-byte
boundary images, canonical table/index overflow chains, and targeted mutations for
every requested cycle, alias, interval, varint, chain-length, and header failure.

## Security Notes

The detector never executes SQLite SQL or allocates based on an untrusted declared
page count. It uses the supplied byte buffer only and keeps chain/graph state in
bounded page-index sets. The test suite also runs cleanly under
AddressSanitizer and UndefinedBehaviorSanitizer.
