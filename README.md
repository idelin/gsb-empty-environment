# ARIES Crash-Recovery Library (C++17)

A zero-dependency, importable C++17 implementation of the ARIES recovery
protocol for a page-oriented storage kernel with **fixed-size slotted pages**
and a **sequential write-ahead log (WAL)**. It implements Analysis, Redo and
Undo exactly, including CLR chains and repeated (nested) crash injection during
recovery, and ships with a deterministic crash-injection test suite.

Build flags are enforced for the library and tests:
`-std=c++17 -Wall -Wextra -Wconversion -Werror` (no external libraries).

## Build and test

```sh
cmake -S . -B build
cmake --build build -j
ctest --test-dir build --output-on-failure
```

The CTest suite runs three registered tests:

- `aries_unit_tests` — slotted-page, WAL framing/CRC/torn-tail, and
  deterministic Analysis/Redo/Undo scenarios (including crash windows inside
  Undo and a half-written checkpoint).
- `aries_nested_crash_stress` — multi-round nested-crash stress with an
  independent WAL-derived oracle, plus byte-for-byte convergence of
  `wal.log`/`pages.dat` across different crash schedules.
- `aries_quickstart` — end-to-end usage example as a smoke test.

The test runner can also be invoked directly:

```sh
./build/aries_tests                       # run every registered case
./build/aries_tests --suite=nested_crash  # only the stress suite
./build/aries_tests --exclude-suite=nested_crash
./build/aries_tests --list
```

## Importing the library

From this tree via CMake:

```cmake
add_subdirectory(path/to/aries-recovery)
target_link_libraries(my_app PRIVATE aries::aries)
```

Or install and use `find_package`:

```sh
cmake --install build --prefix /path/to/install
```

```cmake
find_package(aries 1.0 REQUIRED)
target_link_libraries(my_app PRIVATE aries::aries)
```

A minimal program:

```cpp
#include "aries/database.hpp"
using namespace aries;

DatabaseConfig cfg;
cfg.directory = "/var/lib/my-db";   // contains wal.log and pages.dat
cfg.fsync = true;
auto db = Database::open(cfg);

PageId page = db->createPage();
TxId tx = db->begin();
SlotId slot = db->insertSlot(tx, page, std::vector<uint8_t>{1, 2, 3});
db->updateSlot(tx, page, slot, std::vector<uint8_t>{4, 5, 6});
db->commit(tx);          // forces the commit log, never the data page (NO-FORCE)
db->checkpoint();        // fuzzy checkpoint: BEGIN + END with DPT and ATT

// After a simulated/real crash:
auto reopened = Database::open(cfg);
RecoveryStats stats = reopened->recover();  // Analysis -> Redo -> Undo
```

## On-disk format

- `pages.dat` — fixed `4096`-byte pages; page id `P` occupies byte range
  `[P*4096, (P+1)*4096)`.
  - Page header (32 bytes, little-endian): magic `ARPG`, page id,
    `page_lsn`, slot count, data-area watermark.
  - Slot directory grows forward from offset 32; each 4-byte entry is
    `{uint16 offset, uint16 length}`. Slot data grows backwards from the end
    of the page. Updates may be in-place (same/shorter length) or relocate a
    slot (growth); logged before/after physical slot images make both paths
    recoverable.
- `wal.log` — sequential frames `[magic 'ARL1'][uint32 payload length]
  [uint32 CRC32][payload]`. LSNs are dense monotonic sequence numbers starting
  at 1 and are stored inside each record. A torn or CRC-invalid tail stops
  the scan.

## Log records

| Type | Fields / role |
| --- | --- |
| `UPDATE` | `txid`, `prev_lsn` (per-transaction chain), `page_id`, `slot_id`, `before`/`after` slot images |
| `COMMIT` | commit point; durable append is the transaction’s commit decision |
| `ABORT` | marks rollback; followed by online CLRs and `END` for `abort()` |
| `END` | transaction chain fully complete (committed or fully compensated) |
| `CLR` | compensation of one `UPDATE`; carries `undo_next_lsn` (= the compensated UPDATE’s `prev_lsn`), `compensated_lsn`, and the image to restore |
| `BEGIN_CHECKPOINT` | checkpoint start marker |
| `END_CHECKPOINT` | `begin_checkpoint_lsn`, dirty-page table `DPT` (`page_id -> rec_lsn`) and active-transaction table `ATT` (`txid -> last_lsn`) |

## Recovery algorithm

1. **Analysis** — load `DPT`/`ATT` from the most recent complete
   `END_CHECKPOINT` (the last valid one; a crash between `BEGIN` and `END`
   simply leaves the previous checkpoint in effect), then scan the WAL forward
   to the end. New page modifications add/merge `DPT[page].rec_lsn`; every
   record advances `ATT[tx].last_lsn`; `CLR` installs `undo_next_lsn`;
   `COMMIT` marks committed; `END` removes the transaction. The Redo start is
   `RecLSN = min(DPT.rec_lsn)`.
2. **Redo** — replay every `UPDATE`/`CLR` with LSN `>= RecLSN` in log order.
   A record is applied **only if the page is missing or
   `page_header.page_lsn < record.lsn`**; applying installs the logged after
   image (or the CLR restore image) and sets `page_lsn = record.lsn`. Control
   records are never redone, so updates of aborted transactions and CLRs are
   replayed exactly as required.
3. **Undo** — build a max-heap of active (non-committed, not `END`ed)
   transactions keyed by their next pending undo LSN (for a chain tip that is
   a `CLR`, start at its `undo_next_lsn`; for `ABORT`, start at its
   `prev_lsn`). Pop the largest LSN, compensate that `UPDATE` by writing a
   `CLR` with the correct `undo_next_lsn`, durably flush the CLR before the
   compensated page (WAL protocol), apply the before image, set
   `page_lsn = clr.lsn`, and re-insert the transaction at the CLR’s
   `undo_next_lsn`. When a chain reaches 0, write `END`.

Each recovery step is durable at well-defined boundaries (CLR frame, page
write), so a crash during Undo leaves a state that the next
Analysis/Redo/Undo resumes from: CLRs are replayed idempotently by Redo and
their `undo_next_lsn` continues the chain. Re-running `recover()` on a fully
recovered database is a no-op.

## STEAL / NO-FORCE and crash injection

Normal execution uses STEAL/NO-FORCE: updates mutate cached slotted pages and
log `UPDATE`s synchronously; `flushPage`/`flushAllDirty` may write uncommitted
dirty pages at any time (each page write is preceded by durable WAL writes),
while `commit()` only forces the commit log and never flushes data pages.

Crash simulation is real at the storage boundary: the test harness arms a
`CrashController` hook (`aries::CrashPoint`: `WalAppended`, `PageFlushed`,
`CheckpointEnd`, `AnalysisDone`, `RedoApplied`, `UndoClrDone`,
`RecoveryDone`). A matching schedule throws `aries::InjectedCrash`; the test
then destroys the engine (closing fds) and opens a fresh `Database` on the
same directory. The stress suite performs 24 seeded workloads with 2–3 nested
recovery crashes each and verifies, via an independent oracle that replays
only durable `COMMIT`ed `UPDATE`s, that every one of the 64 slots per seed
matches and the committed-transaction set equals the WAL commit set. A
separate deterministic test proves that three different crash schedules
produce byte-identical `wal.log` and `pages.dat`.

## Layout

```
include/aries/   Public headers (types, slot_page, log_record, wal,
                  page_file, page_manager, crash, recovery, database)
src/              Library implementation (target `aries`, alias `aries::aries`)
tests/            Minimal test registry + all test cases and crash helpers
examples/         quickstart.cpp
cmake/            Package config template for installed `find_package` use
```
