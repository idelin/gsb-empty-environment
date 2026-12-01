// Package txengine is a dependency-free implementation of the Percolator
// distributed transaction protocol over a sharded Data/Lock/Write store.
//
// The engine stores committed versions in the Write column family, uncommitted
// values in the Data column family, and transaction locks in the Lock column
// family.  A transaction reads a stable snapshot at its start_ts and commits
// versions in timestamp order.
//
// Async commit is supported as an extension of the normal Percolator commit
// protocol.  Every lock of an async transaction carries the complete secondary
// key set and a reserved min_commit_ts.  Once all prewrite locks are present,
// any reader can finish the transaction.  The final commit timestamp is the
// maximum min_commit_ts over all locks, which guarantees that all readers of
// an async transaction agree on the same commit version.
package txengine
