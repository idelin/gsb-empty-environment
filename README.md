# COW B+Tree for Filesystem Metadata

A dependency-free, embeddable C++17 copy-on-write B+Tree engine. It uses a
fixed pool of 4096-byte pages, CRC32C-protected page headers, multi-version
read-only snapshots, and queue-driven deferred reference-count reclamation.

## Build and Test

```sh
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The targets compile with `-std=c++17 -Wall -Wextra -Wconversion -Werror`
(plus `-Wshadow -Wpedantic`). The unit test binary is
`build/cowbtree_tests`.

## Layout

- `include/cowbtree/page_format.hpp`: fixed page layout, little-endian codecs,
  node records, capacity and half-full constants.
- `include/cowbtree/page_pool.hpp`: 4096-byte page storage, free bitmap,
  reference counts and reclaim queue.
- `include/cowbtree/btree.hpp`: `BTree`, `Transaction` and move-only
  `Snapshot` APIs.
- `src/`: CRC32C, page codec, page pool and B+Tree implementation.
- `tests/test_cow_btree.cpp`: deterministic unit and lifecycle tests.

## Usage

```cpp
#include "cowbtree/btree.hpp"

cowbtree::BTree tree(1024);

{
    cowbtree::Transaction txn = tree.begin_transaction();
    txn.put(1001, 0x51);
    txn.put(1002, 0x52);
    txn.commit();
}

cowbtree::Snapshot snapshot = tree.create_snapshot(); // O(1) root ref increment
tree.put(1001, 0x99);

auto old_value = snapshot.get(1001); // still 0x51
snapshot.release();                  // deferred refcount push-down/reclaim
```

`Snapshot` is move-only and also releases itself in its destructor. Explicit
`BTree::release_snapshot(id)` followed by `BTree::reclaim_pending()` exposes
the two-phase queue path used by the tests.

## Page Format

Every page is exactly 4096 bytes. The 32-byte header contains:

| Offset | Size | Field |
|---:|---:|---|
| 0 | 4 | Magic `0x434F5731` |
| 4 | 4 | Page id / pool slot |
| 8 | 8 | Transaction generation |
| 16 | 4 | CRC32C (Castagnoli) over the header and body, excluding the CRC field itself |
| 20 | 2 | Node type: leaf or internal |
| 22 | 2 | Flags |
| 24 | 4 | Key count |
| 28 | 4 | Internal first child; invalid for leaf pages |

Leaf records are 16 bytes (`uint64 key`, `uint64 value`). Internal records are
16 bytes (`uint64 separator key`, `uint32 child`, `uint32 reserved`), with
the first child stored in the header link field. This gives 254 records per
node and a non-root minimum occupancy of 127 keys.

## COW and Reclamation Semantics

- A committed mutation copies every node on the root-to-leaf path and publishes
  a new root id. Existing pages and all live snapshot roots remain immutable.
- `create_snapshot()` only appends a snapshot record and increments the root
  reference count; it never traverses the tree.
- Page reference counts represent incoming root/ownership and parent-child
  edges across all live versions.
- When a reference reaches zero, the page is appended to the reclaim queue.
  When an internal zero-ref page is drained, each direct child reference is
  decremented and newly zero children are enqueued.
- Split nodes are balanced around half capacity. Deletion underflow merges with
  an adjacent sibling when the combined record count fits; otherwise the pair
  is redistributed evenly. Every non-root node remains at least half full.
- After a stable reclaim point, the free bitmap count equals the pool size
  minus the exact union of pages reachable from the current committed root and
  all live snapshot roots. `BTree::inspect_conservation()` verifies this and
  cross-checks the free bitmap words.

## Test Coverage

The unit tests verify:

- CRC32C known-answer vector and page magic/id/generation/CRC fields.
- Repeated keys and boundary keys around the 254-record split threshold.
- Split/merge/redistribution half-full invariants and deleting an entire tree.
- Multiple generations of snapshots, shared subtrees, old snapshot reads after
  newer commits, ordered snapshot deletion and exact reclaim.
- Explicit and destructor-driven transaction rollback with identical free-page
  counts and reference counts.
- Fixed four-page pool exhaustion followed by rollback and conservation.
- Deterministic randomized insert/update/delete/snapshot lifecycle with
  periodic reachable-set/free-bitmap conservation checks.
