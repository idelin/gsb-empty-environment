# Buddy Allocator

A dependency-free C++17 buddy allocator for page-frame managers and block
device contiguous-extent allocation. It manages power-of-two page blocks in
the range `order in [0, MAX_ORDER]`, supports arbitrary (non-power-of-two)
physical capacities and hardware reserved holes, and guarantees that blocks
can never coalesce across a reserved region.

## Features

- **Arbitrary capacity.** The total page count need not be a power of two.
  Initialization walks every legal gap between reserved ranges and decomposes
  it into the largest naturally aligned power-of-two chunks
  (`releaseRange`), then lets cascade merging form the maximal buddy blocks.
- **Reserved holes.** `ReservedRange{begin, end}` (half-open) ranges are
  sorted, merged and tagged. Reserved pages never carry `FLAG_FREE`, so the
  merge test rejects any buddy that would span a hole.
- **Recursive split.** `Alloc(order)` takes the smallest non-empty order,
  splits it one level at a time, and pushes each right half onto the
  lower-order intrusive doubly linked list.
- **Exact allocation.** `AllocExact(n)` takes the smallest covering
  power-of-two block and immediately returns every tail power-of-two chunk,
  eliminating internal fragmentation. Release it with `FreeExact`.
- **Aligned allocation.** `AllocAligned(n, alignment)` reserves `n`
  contiguous pages whose start PFN is a multiple of `alignment`
  (power-of-two alignment), while never touching a reserved page.
- **Safe release.** `Free(pfn, order)` validates range, natural alignment,
  allocated (non-free, non-reserved) head state and rejects double frees,
  tail-page frees and out-of-range frees before any list mutation.
- **Cascade merge.** Buddies are computed with
  `buddy = pfn ^ (1ULL << order)`; merging continues upward while the buddy
  is a free head of the same order and does not cross a hole.
- **Embeddable.** Use `InitExternal` with caller-provided `Page[]` and
  list-head arrays for zero heap allocation in a kernel; `Init`/`Create`
  allocate metadata internally.

## Layout

- `include/buddy_allocator.hpp` — header-only implementation.
- `tests/test_buddy.cpp` — self-contained test suite (no third-party code).
- `CMakeLists.txt`, `Makefile` — build entry points.

## Build and Test

```sh
make test
# or
cmake -S . -B build-cmake
cmake --build build-cmake
ctest --test-dir build-cmake --output-on-failure
```

The library and tests compile cleanly with:

```sh
g++ -std=c++17 -Wall -Wextra -Wconversion -Werror
```

## Quick Start

```cpp
#include "buddy_allocator.hpp"

buddy::ReservedRange holes[] = {{64, 96}, {200, 210}};
auto allocator = buddy::BuddyAllocator::Create(1024, holes, 2);

auto block = allocator->Alloc(2);                 // 4 pages, 4-aligned
auto exact = allocator->AllocExact(5);            // 5 pages, no tail waste
auto aligned = allocator->AllocAligned(7, 16);    // 7 pages, 16-aligned

allocator->Free(*block, 2);
allocator->FreeExact(*exact, 5);
allocator->FreeExact(*aligned, 7);
```

## API Reference

| Method | Description |
| --- | --- |
| `Create(total_pages, ranges, count)` | Factory; `std::nullopt` on invalid input. |
| `Init(...)` / `InitExternal(...)` | Reinitialize with owned or caller storage. |
| `Alloc(order)` | Allocate `2^order` naturally aligned pages. |
| `AllocExact(num_pages)` | Allocate exactly `num_pages` contiguous pages. |
| `AllocAligned(num_pages, alignment)` | Power-of-two aligned contiguous reservation. |
| `Free(pfn, order)` | Validate and release an `Alloc` block; returns success. |
| `FreeExact(pfn, num_pages)` | Release an exact/aligned reservation. |
| `FreeSnapshot()` | Sorted `(pfn, order)` view of every free block. |
| `FreePages()` / `ReservedPages()` / `AllocatedPages()` | Accounting. |

All failed allocations return `std::nullopt`; all invalid frees return
`false` without modifying any list.

## Complexity

- `Alloc` / `Free`: `O(MAX_ORDER) = O(log N)` list operations.
- `AllocExact` / `FreeExact`: `O(log N)` chunks, each merged in `O(log N)`.
- Initialization: `O(N log N)` worst case for metadata tagging and chunk
  merging; intrusive list operations themselves are `O(1)` each.

## Invariants Enforced by the Tests

- Non-power-of-two capacity decomposes into maximal aligned blocks.
- Multiple, overlapping reserved holes are merged and never allocated.
- Recursive split pushes right halves onto the correct lower-order lists.
- Double free, misaligned, out-of-range, tail-page and reserved-page frees
  are all rejected and leave the lists unchanged.
- `AllocExact` returns tail chunks immediately (`AllocatedPages` equals the
  requested size, not the covering block size).
- Buddies separated by a hole never coalesce.
- A randomized high-intensity workload (power-of-two, exact and aligned
  allocations interleaved with frees) restores 100% of the space: after all
  slots are released the free snapshot is identical to the initial snapshot.
