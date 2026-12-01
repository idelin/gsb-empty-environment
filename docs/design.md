# Slab Allocator Design

## 1. Overview

`slab_alloc::Allocator` is a fixed-arena, multi-size-class, thread-safe slab
allocator intended for low-latency storage and networking infrastructure.

- No global allocator calls after construction: every byte of allocator state
  lives inside the caller-provided contiguous arena.
- Zero external dependencies beyond the C++17 standard library.
- Compiles cleanly under `-std=c++17 -Wall -Wextra -Wconversion
  -Wsign-conversion -Wshadow -Wold-style-cast -Werror`.

## 2. Arena Layout

The arena base must be page aligned (`kPageSize = 4096`) and its size a page
multiple. The constructor partitions the region into:

1. `GlobalHeader` — atomics, configuration, pointers to the other regions.
2. Page table (`PageInfo[]`) — one entry per data page; maps any object
   address back to its owning slab via `address -> page index -> slab index`.
   This is the page-aligned slab metadata location mechanism.
3. Slab header pool (`SlabHeader[]`) — one header per data page, linked into a
   free list and handed out when a new slab is carved.
4. Thread cache array (`ThreadCache[]`) — one slot per attachable thread.
5. Data region — page-aligned tail managed by the central buddy page pool.

The metadata footprint depends on the data-page count, so a short fixed-point
loop settles the split before placement.

## 3. Size Classes

25 classes span 16 B to 64 KiB using `2^k` and `1.5 * 2^k` steps:
`16, 24, 32, 48, ..., 49152, 65536`. A request maps to the smallest class that
holds it via a binary search. Each class is backed by slabs whose page count is
a power of two (1 to 32 pages) chosen to hold roughly eight objects while
staying within the buddy allocator's block constraints.

Object slots are placed at a 16-byte-aligned stride. Classes whose size is not
16-aligned (for example 24 B) therefore use a 32-byte stride, guaranteeing that
every returned pointer is at least 16-byte aligned.

## 4. Central Buddy Page Pool

The data region is initialized as power-of-two buddy blocks (a largest block
plus recursively smaller tail blocks). Allocation splits a block down to the
requested order; freeing coalesces each block with its aligned buddy while the
buddy is free and of matching order. Only a block's head page participates in
the buddy free lists; interior pages stay marked in-use so they are never
mistaken for free buddies. A single spinlock (`central`) guards the pool and
the slab header free list; it is never taken on the allocation/free fast path
for thread-local hits.

## 5. Thread-Local Cache

Each attached thread owns a `ThreadCache` holding a linked list of partial
slabs per size class. Allocation pops the first free node in O(1). When every
cached slab for a class is exhausted, `RefillLocal` drains remote-free stacks,
adopts orphaned slabs, returns empty slabs (release builds), and only then
carves a fresh slab from the central pool.

Threads attach lazily through a CAS on an `owner_key` in each cache slot and
detach on thread exit via a `thread_local` destructor. Live slabs belonging to
a detaching thread move to a per-class orphan list rather than being freed,
so in-flight objects survive owner-thread teardown.

## 6. Lock-Free Remote Free (MPSC Stack)

Every slab carries an atomic remote-free stack top. The pointer is packed with
a 4-bit ABA tag in its low bits (object pointers are 16-byte aligned, leaving
those bits free).

- A free on a non-owner thread, or on an unattached thread, performs a single
  CAS push: write the node link, then compare-and-swap the packed top. No lock
  of the owner thread is ever acquired on the free path.
- The owner reclaims the whole stack with one `atomic exchange(0)` and splices
  the batch onto its local free chain. Reclaim happens lazily before an
  allocation, or explicitly through `ReclaimRemoteFrees()`.

Only the owner ever pops the remote stack, and every pushed node's link is
rewritten under the CAS, so the classic Treiber-stack ABA corruption cannot
occur; the tag still provides defense in depth.

## 7. Slab Recycling

A slab's `live` counter tracks outstanding objects. When it reaches zero on
the owner thread, any remote stack is drained first. In release builds the slab
is unlinked from the thread cache and returned to the central pool, where buddy
coalescing recombines adjacent free pages for large-block reuse. Debug builds
retain idle slabs (and their page-table entries) so that a later double free
remains recognizable; `ReleaseIdleSlabs()` performs explicit recycling.

## 8. Debug Safety Checks

When `debug_checks` is enabled (default), each slab keeps a 256-bit allocation
bitmap. `Free` validates, in order:

1. Non-null.
2. Address inside the data region (rejects foreign and metadata pointers).
3. 16-byte alignment.
4. A backing slab exists for the containing page.
5. The address is an object-slot boundary (rejects interior pointers).
6. The bitmap marks the slot allocated (rejects double free).

Every rejection returns a distinct `FreeResult` code, increments accounting
counters, and leaves allocator state intact.

## 9. Byte Accounting

Atomic counters track reserved pages, free pool bytes, class-granulated live
bytes, live objects/slabs, cumulative allocations/frees, remote frees/drains,
slab refills/returns, buddy merges, failed allocations, rejected frees and
detected double frees. The invariant
`bytes_reserved + bytes_free == data_bytes` holds at every quiescent point and
is asserted by the test suite.
