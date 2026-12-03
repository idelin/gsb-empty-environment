// Package deltamain implements an importable hybrid HTAP storage layer
// coordinating an immutable columnar Main Store with row-oriented delta
// write buffers and online, non-blocking Delta-to-Main merges.
//
// # Sandwich topology
//
// Every published View is an immutable three-layer topology:
//
//   - Main: a read-only, dictionary-compressed column segment;
//   - Delta1: a frozen row-oriented layer selected for the next merge;
//   - Delta2: the active row-oriented buffer receiving new commits.
//
// Merge freezes Delta2 into Delta1, immediately publishes a fresh empty
// Delta2 (so writes never stall), builds a replacement column segment in
// the background, then atomically swaps the global view pointer.
//
// # MVCC visibility
//
// Each row carries an insert commit timestamp and every layer owns an
// independent delete bitmap that also records delete timestamps. A row
// is visible to a snapshot with read watermark readTS iff
// insertTS <= readTS and there is no delete tombstone with
// deleteTS <= readTS. Point lookups walk layers newest->oldest, so the
// newest version always shadows older copies: a key can never be
// double-visible and a deleted row can never resurrect.
//
// Transaction reads overlay the pinned snapshot with the transaction's
// own buffered mutations, which gives correct same-transaction
// delete-then-insert semantics before commit.
//
// # Safe reclamation
//
// Snapshots and open transactions pin their view with a reference
// count. A merge retires the previous topology instead of freeing it;
// old layers become unreachable only after every long-running reader
// releases its snapshot.
package deltamain
