# Slab Allocator

An importable C++17 multi-core slab memory allocator for low-latency storage
and networking infrastructure. It runs entirely on a caller-provided,
page-aligned contiguous arena and has zero external dependencies.

## Features

- **Fixed arena**: no system allocator calls after construction; all metadata
  lives inside the supplied memory region.
- **25 size classes** from 16 B to 64 KiB (`2^k` and `1.5 * 2^k` steps).
- **Page-aligned slab metadata**: an in-arena page table maps any object
  address back to its owning slab in O(1).
- **Thread-local cache**: small allocations pop an O(1) thread-local free
  chain; exhausted caches batch-refill from a central buddy page pool.
- **Lock-free remote free**: cross-thread frees CAS-push onto the owning
  slab's MPSC stack (with a packed ABA tag); the owner bulk-reclaims it with a
  single atomic exchange, never taking the owner's lock on the free path.
- **Buddy coalescing**: empty slabs return to the central pool and adjacent
  free pages merge for large-block reuse.
- **Debug safety**: double free, out-of-arena, misaligned, interior and
  metadata pointers are all rejected with a distinct `FreeResult` code.
- **Byte accounting**: atomic counters with conservation invariants.

See [`docs/design.md`](docs/design.md) for the full design.

## Building

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The library target is `slab_allocator` with the importable alias
`slab_allocator::slab_allocator`. Sources compile under
`-std=c++17 -Wall -Wextra -Wconversion -Wsign-conversion -Wshadow
-Wold-style-cast -Werror`.

## Usage

```cpp
#include "slab_alloc/slab_allocator.hpp"

// Arena must be page aligned and a multiple of the page size.
void* memory = std::aligned_alloc(slab_alloc::kPageSize, arena_bytes);
slab_alloc::Allocator allocator(memory, arena_bytes);

void* obj = allocator.Allocate(128);          // O(1) thread-local pop
// ...possibly freed from a different thread...
slab_alloc::FreeResult rc = allocator.Free(obj);

allocator.ReclaimRemoteFrees();               // explicit MPSC drain
allocator.ReleaseIdleSlabs();                 // return idle slabs + coalesce
std::free(memory);
```

`Callocate`, `GetStats`, `NumSizeClasses` and `SizeClassBytes` are also
provided. Invalid `Free` arguments never corrupt state and report the reason
through `FreeResult`.

## Tests

`tests/test_main.cpp` covers size-class behavior, all-class allocation,
exhaustion and reuse, calloc, invalid-pointer rejection, large-class
allocation, paired remote free, an 8-producer/8-consumer cross-thread stress
test, a 16-thread no-double-allocation stress test with foreign-thread frees,
byte-accounting conservation and explicit reclaim. The suite passes cleanly
under AddressSanitizer/UBSan and ThreadSanitizer.
