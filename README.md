# xlog — XFS-style CIL + AIL transaction scheduler (C++17, stdlib-only)

An embeddable in-memory model of the XFS v5 delayed logging pipeline.
Transactions merge in a Committed Item List (CIL), are flushed in batches as
single checkpoints onto a circular log, and tracked in an Active Item List
(AIL) that drives ordered writeback and log-tail advancement.

## Components

- `include/xlog/cil.hpp`, `src/cil.cpp` — CIL contexts. Repeated modifications
  of the same object inside one not-yet-pushed context overwrite the dirty
  vector in place, leaving exactly one payload. `reservation_delta` is the
  signed reservation difference (shrinking a payload returns space), and
  `log_bytes` tracks the eventual on-log footprint used for the push threshold.
- `include/xlog/circular_log.hpp`, `src/circular_log.cpp` — fixed-size ring.
  Every reservation is one contiguous span; a span that would wrap is preceded
  by a padding segment so real records stay contiguous. Prefixes are reclaimed
  strictly by LSN. `neededReclaimLsn()` returns the smallest LSN whose reclaim
  makes a blocked reservation fit.
- `include/xlog/ail.hpp`, `src/ail.cpp` — AIL with dual indexes
  (`map<LSN, set<oid>>` and `map<oid, set<LSN>>`). Entries are LSN-ordered.
  Inserting a newer checkpoint never removes or moves an object's older LSN,
  so the log tail cannot overtake an unflushed older modification.
- `include/xlog/log_manager.hpp`, `src/log_manager.cpp` — orchestrator with a
  push thread (freeze/sequence switch, START/COMMIT checkpoint framing with one
  shared `commit_lsn`) and a flush thread (target-LSN batch writeback, then
  tail-constrained log reclamation).
- `include/xlog/record.hpp`, `src/record.cpp` — portable fixed-width record
  serialization (no packed structs).

## Key invariants

1. One payload survives per object per CIL context; reservation accounting
   follows the exact merge delta.
2. A push atomically freezes the live context and opens the next sequence;
   each checkpoint gets a single `commit_lsn` on its START and COMMIT records.
3. An object keeps one AIL entry per checkpoint LSN until that version reaches
   disk. The tail only advances to just below the oldest remaining AIL LSN.
4. On a full ring the push blocks on the ring condition variable; the flush
   thread computes the precise reclaim target LSN, batch-writes those objects,
   and reclaims the prefix to wake the blocked reservation. No busy wait and
   no self-deadlock.

## Build and test

```sh
cmake -S . -B build
cmake --build build
ctest --test-dir build --output-on-failure
```

The library and tests compile with
`-Wall -Wextra -Wconversion -Wsign-conversion -Wpedantic -Werror`.
Run a single case with `XLOG_ONLY=<name> build/tests/xlog_tests`.

## Embedding

Construct `xlog::LogManager` with `xlog::Options` and a `WritebackSink`
callback that persists an object's latest payload to primary storage. Submit
work through `commit()`, force a checkpoint with `forceSync()`, and optionally
drive individual writebacks with `flushObject()` / `flushOldest()`.
