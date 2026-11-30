// Package pgmvcc implements the transaction-id, heap-tuple visibility and
// VACUUM/FREEZE rules used by a PostgreSQL-style heap storage engine.
//
// The package is self-contained and has no dependencies outside the Go
// standard library.  It models four coupled pieces:
//
//   - 32-bit, wrap-aware TransactionId arithmetic.  Ordinary ids occupy
//     3..0xffffffff; 0, 1 and 2 are Invalid, Bootstrap and Frozen.
//   - MVCC snapshots (xmin, xmax, xip and curcid) and a CLOG interface.
//   - Heap tuple visibility with command-id checks, aborted subtransactions,
//     lock-only xmax values and MultiXact member lists.
//   - VACUUM and VACUUM FREEZE scans that classify tuples, freeze old xmins,
//     clean stale row locks and advance relfrozenxid/relminmxid without ever
//     leaving an unfrozen live tuple or active transaction behind the
//     watermark.
//
// All xid comparisons are modulo 2^32.  FrozenTransactionId precedes every
// ordinary transaction id, so freezing a row cannot change its visibility when
// the counter wraps from 0xffffffff to 3.
package pgmvcc
