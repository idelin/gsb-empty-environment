# FTL Core Design Notes

## 1. Data model

The core models `total_blocks` physical erase blocks. Each block has
`pages_per_block` page slots. `logical_pages` is the host-visible LBA count.
A fixed number of blocks at the end of the physical address space is reserved
as the OP pool.

```text
physical slots = total_blocks * pages_per_block
normal capacity = (total_blocks - op_reserve_blocks) * pages_per_block
logical_pages <= normal capacity
```

The default `logical_pages` is 75% of normal capacity. Tests use approximately
57% to exercise GC while leaving enough garbage-collection headroom.

### PEB state transitions

```text
                 allocate (min erase)
      FREE ----------------------------------> ACTIVE
       ^                                         |
       |                                         | write cursor reaches end
       | erase (count++)                         v
       |                                       FULL
       |                                         |
       |                                         | copy valid pages + erase
       +-----------------------------------------+

      any state ---- fault / wear-out ----> BAD
```

- `FREE`: erased, `write_cursor == valid_pages == invalid_pages == 0`.
- `ACTIVE`: `write_cursor < pages_per_block`.
- `FULL`: `write_cursor == pages_per_block`.
- `BAD`: retired in BBT. Outside read-only mode, it owns no valid pages.

### Page lifecycle

```text
Erased --program--> Staged --commit--> Valid --overwrite/GC--> Invalid
                       |
                       +--copy failure--> Invalid (destination retired)

Block erase resets every slot to Erased.
```

Only `Valid` pages participate in L2P conservation. `Staged` pages exist only
inside a relocation transaction and are never visible to a committed mapping.

## 2. L2P transaction boundaries

### Host write

1. Select the partially filled open block with the largest write cursor.
2. If none exists, allocate a free block with minimum `erase_count`.
3. Program one page as `Staged`.
4. On success, atomically update L2P and invalidate the previous physical page.
5. On a media fault, retire the target block, rescue its prior valid pages, and
   retry the host page on another block.

The old mapping is not invalidated until the new page is programmed. A failed
host write therefore leaves the previous version readable.

### Relocation (GC, static WL, rescue)

1. Choose a fresh destination block (minimum wear for GC, maximum wear for
   static WL, OP spare for rescue).
2. Program every source valid page into the destination as `Staged`.
3. If any program fails, retire the destination and leave every source mapping
   unchanged.
4. If all pages program successfully, commit all mappings in one batch.
5. Erase/reclaim the source.

The batch commit contains no media operation, so it cannot be interrupted by an
injected NAND fault. This is the atomicity boundary used by the simulation.

## 3. Wear leveling

### Dynamic

The normal free pool is ordered by `(erase_count, peb)`. Allocation always
removes the first element, which is the free block with minimum erase count.
This is the default path for host writes and GC destinations.

### Static

Definitions:

```text
max_managed = max erase_count over non-BAD, non-OP blocks
cold_min    = min erase_count over FULL, valid_pages > 0, age >= wl_min_age_ops
```

Trigger:

```text
max_managed - cold_min > wear_delta_threshold
```

The source is the coldest full data block that has been quiet for at least
`wl_min_age_ops` program operations. The age filter prevents a freshly filled
low-wear block holding hot data from being mistaken for cold data. The
destination is the normal free block with maximum erase count. It must satisfy:

```text
destination.erase_count >= source.erase_count + wl_min_improvement
destination.erase_count >  source.erase_count
```

The source is erased after migration and re-enters the free pool with its low
erase count. The next dynamic allocation consumes it for hot writes.

### Why this cannot ping-pong

Data always moves from a lower-wear block to a strictly higher-wear block.
The source becomes an empty low-wear block, not data that can immediately be
selected as the coldest *data* block. A `wl_cooldown_ops` gap and the
`wl_min_age_ops` age filter also prevent a second migration in the immediately
following operations. Therefore the same cold data cannot be moved back to the
block it just left; reverse migration would require a destination with a still
higher erase count, which is the intended direction of wear, not a loop.

The measured 240k-write skew test performs 507 migrations, about 0.21% of host
writes, and raises WAF from 1.073 to 1.137.

## 4. GC victim selection

Only `FULL` blocks with at least one invalid page are candidates:

```text
age     = program_seq - last_write_seq
benefit = invalid_pages * (1 + age / 1024)
cost    = valid_pages + 1
score   = (benefit / cost) * (1 + gc_wear_penalty * erase_count / max_pe_cycles)
```

The wear factor makes an equally dirty, older block preferable to a low-wear
block, while the invalid/valid ratio still dominates. Ties break by lower PEB.

If the victim has no valid pages, no destination block is needed. That path is
important when the free pool is empty and only fully invalid blocks remain.

## 5. Bad-block handling and OP

Fault injection is an optional `std::function<bool(const FaultEvent&)>`.
The event identifies:

- operation: program or erase;
- source: host, GC, static WL, rescue;
- PEB and page index.

### Program fault

```text
target block retired -> BBT entry -> valid pages snapshotted
  -> take OP spare -> program all pages (Staged)
  -> all OK: batch L2P commit -> spare becomes data block
  -> spare fault: retire spare, try next OP spare
  -> no spare: read-only
```

The failed page itself was never marked valid, so the host's previous mapping
remains intact.

An OP spare is consumed when a retired block still owns valid pages that must
be rescued. If a fault hits a block with no valid pages (for example the first
page of a freshly allocated block, or a failed relocation destination), the
block is still retired into BBT, but no OP data copy is needed; the loss is
reflected in the normal free-block count and the safety-line check.

### Erase fault

Erase is only attempted after all valid pages have been relocated. The block is
therefore empty (or fully invalid). An erase fault retires it in BBT without
data loss; the free pool simply does not gain a block.

### Read-only degradation

Read-only is entered when:

- a bad block with valid data needs rescue and no OP spare remains; or
- `free_block_count() + op_spare_count() < readonly_safety_blocks`.

In read-only mode all mutating paths return `Status::ReadOnly`. Reads and the
existing L2P remain available. A BAD block that could not be rescued is allowed
to retain its valid pages only in this mode, so the committed data remains
readable and mapping conservation still holds.

## 6. Invariants checked by `validate()`

For every PEB:

```text
count(Valid)   == block.valid_pages
count(Invalid) == block.invalid_pages
count(Staged)  == 0 outside a transaction
count(Valid) + count(Invalid) + count(Staged) == block.write_cursor
FREE  => write_cursor == valid_pages == invalid_pages == 0
ACTIVE=> write_cursor < pages_per_block
FULL  => write_cursor == pages_per_block
BAD   => valid_pages == 0 unless read-only
```

For every LBA:

```text
L2P[lba] == (peb, page)
  => page is Valid
  => page_lba[peb,page] == lba
  => block is not FREE, and is not BAD outside read-only
```

For every Valid page:

```text
page_lba[peb,page] == lba
  => L2P[lba] == (peb, page)
```

The two directions plus `mapped_pages == total_valid_pages` prove that each
valid LBA maps to exactly one valid physical page and that no valid page is
orphaned.

Pool invariants:

```text
free_pool key == (block.erase_count, peb)
op_spares key == (block.erase_count, peb)
free and OP sets are disjoint
open blocks are ACTIVE with write_cursor < pages_per_block
```

## 7. Complexity

- Host write: O(log N) allocation plus O(1) mapping; maintenance may scan O(N).
- GC victim selection: O(N).
- Static WL check: O(N).
- `validate()`: O(N * pages_per_block + logical_pages).

The implementation prioritizes auditability and invariant checking over
controller-scale indexing. The public metadata structures are deliberately
small and can be replaced by fixed-capacity arrays for a firmware build without
changing the algorithms.
