# ART: C++17 Adaptive Radix Tree

A dependency-free, binary-safe adaptive radix tree for in-memory index layers.
It supports variable-length keys (including NUL bytes and prefix relationships
such as `ab` / `abc`), point lookup, insertion, deletion, and lexicographically
ordered prefix/range scans. Concurrency uses Optimistic Lock Coupling (OLC),
per-node 64-bit version locks, node replacement with `obsolete` marking, and
epoch-based reclamation (EBR).

## Layout

- `include/art/adaptive_radix_tree.h`: public C++17 API.
- `src/adaptive_radix_tree.cpp`: ART nodes, OLC, EBR, scans, and implementation.
- `tests/art_unit_tests.cpp`: prefix/binary keys, full Node4→Node16→Node48→
  Node256 upgrade and reverse downgrade, differential and EBR lifecycle tests.
- `tests/art_stress_tests.cpp`: multi-thread mixed insert/get/erase stress and
  concurrent full-gradient phases.
- `examples/basic_demo.cpp`: minimal usage example.

## Build and test

The library and tests already use the required strict flags:
`-std=c++17 -Wall -Wextra -Wconversion -Werror`.

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

Run the demo:

```sh
./build/art_demo
```

### Sanitizer builds

```sh
cmake -S . -B build-asan -DART_ENABLE_ASAN=ON
cmake --build build-asan -j
ctest --test-dir build-asan --output-on-failure

cmake -S . -B build-tsan -DART_ENABLE_TSAN=ON
cmake --build build-tsan -j
TSAN_OPTIONS=halt_on_error=1 ctest --test-dir build-tsan --output-on-failure
```

The ASan/UBSan and TSan configurations instrument both `libart` and the test
binaries. In sandboxes where LeakSanitizer cannot use ptrace, prefix the ASan
CTest command with `ASAN_OPTIONS=detect_leaks=0`.

## Import from another C++17 program

Link the `art` CMake target or compile the implementation directly:

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Wconversion -Werror \
    -Iinclude your_app.cpp src/adaptive_radix_tree.cpp -pthread -o your_app
```

Example:

```cpp
#include "art/adaptive_radix_tree.h"

int main() {
    art::AdaptiveRadixTree tree;

    tree.insert("user:1", 1001);
    tree.upsert("user:1", 1002);

    std::uint64_t row_id = 0;
    if (tree.get("user:1", row_id)) {
        // row_id == 1002
    }

    for (const art::Entry& entry : tree.prefix_scan("user:")) {
        // Entries are returned in byte-wise lexicographic order.
    }

    auto range = tree.range_scan("user:1", "user:2"); // [lower, upper)
    tree.erase("user:1");
}
```

`std::string_view` keys may contain embedded NUL bytes. Values are `std::uint64_t`
row identifiers/payloads, matching an in-memory database index use case.

## Concurrency and structural design

- Every node has a 64-bit version word with a locked bit and an obsolete bit;
  the low bits are the version counter.
- Read-only traversal loads versions without taking locks. It validates each
  node after reading its prefix, slots, terminal pointer, and child pointer.
  Locked/obsolete nodes or version changes cause the whole read to retry from
  the root.
- Writers use short exclusive version locks. Structural replacement follows
  parent-before-child lock order. Normal in-place slot updates use atomic slot
  arrays under the node lock; capacity changes create the next node type and
  replace the pointer in the parent (or the atomic root).
- Node capacities and hysteresis:
  - `Node4`: 4 slots, grows to `Node16` when full.
  - `Node16`: 16 slots, grows to `Node48`; shrinks to `Node4` below 4 children.
  - `Node48`: 48 slots, grows to `Node256`; shrinks to `Node16` at 16 children.
  - `Node256`: 256 direct byte slots; shrinks to `Node48` at 48 children.
- Compressed prefixes store up to 16 bytes inline. Longer prefixes use an
  owned extension allocation. Prefix mismatches split the compressed path,
  preserve prefix-key termination through a node terminal leaf, and keep the
  delayed long-prefix comparison path covered by tests.
- Replaced nodes are marked obsolete and retired to EBR. Each operation holds
  an EBR guard that registers its epoch slot; reclamation frees records only
  after no active guard can still observe their epoch. This prevents dangling
  access and allocator-reuse ABA.
- Deletion removes the leaf/terminal, updates slot counts, applies type
  downgrade hysteresis, removes empty nodes, and collapses unary non-terminal
  nodes while merging compressed prefixes.

`clear()` is intended for use after all other threads have stopped; all other
documented methods are thread-safe and may run concurrently.

## Verification performed

- Strict library and test compilation with the requested warning flags.
- Unit coverage for CRUD, binary/NUL keys, prefix coexistence, long prefix
  extension splitting, all node gradient transitions and reverse downgrades,
  randomized differential checking against an ordered `std::map`, and repeated
  EBR/tree lifecycle cycles.
- Multi-thread mixed workloads with 8 workers and up to 120,000 operations per
  run, plus concurrent 256-key gradient growth and deletion phases.
- ASan+UBSan and ThreadSanitizer builds of the fully instrumented library and
  tests; TSan long runs reported no data races or deadlocks.
