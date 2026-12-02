// Package mvcc implements a sharded multi-version key-value store with
// transaction support on top of the hlc package.
//
// It provides three cooperating mechanisms used by geo-distributed
// transactional stores (such as CockroachDB):
//
//   - uncertainty restarts: a reader at readTS treats any visible version in
//     the half-open interval (readTS, readTS+maxOffset] as an uncertain write
//     and aborts with ReadWithinUncertaintyIntervalError carrying the
//     conflicting timestamp; ObservedTimestamps prune the interval per node.
//   - write intents and PushTxn: uncommitted values are stored as intents;
//     readers push the holder's timestamp while conflicting writers either
//     push or abort the holder according to priority.
//   - timestamp cache: the highest timestamp at which each key was read is
//     remembered; transactions that try to commit a version at or below that
//     timestamp fail with WriteTooOldError so the already-served snapshot
//     cannot be invalidated.
//
// The package only depends on the Go standard library and the local hlc
// package.
package mvcc

import (
	"errors"
	"fmt"
	"time"

	"prescreen.local/ps-76a561d8b7/hlc"
)

// NodeID identifies a node hosting shards.
type NodeID string

// TxnID identifies a transaction attempt.
type TxnID string

// ErrIntentWaitTimeout is returned (non-retriably) when waiting for a foreign
// write intent exceeds IntentWaitTimeout. It normally indicates a bug in
// intent cleanup rather than expected contention.
var ErrIntentWaitTimeout = errors.New("mvcc: timed out waiting for foreign write intent")

// IntentWaitTimeout bounds how long a reader or writer waits for a foreign
// intent to resolve. Intent resolution always broadcasts on a per-key channel,
// so the timeout only fires when progress is genuinely impossible.
var IntentWaitTimeout = 10 * time.Second

// retriable marks errors for which the transaction executor may transparently
// restart the transaction with an advanced read timestamp.
type retriable interface {
	Retriable()
}

// IsRetriable reports whether err triggers a transaction restart.
func IsRetriable(err error) bool {
	var r retriable
	return errors.As(err, &r)
}

// ReadWithinUncertaintyIntervalError means a version was found inside the
// reader's uncertainty interval (readTS, maxTS] on a node for which the
// transaction has no observed timestamp proving the version predates it. The
// transaction must restart with readTS advanced to ConflictTS (or later).
type ReadWithinUncertaintyIntervalError struct {
	ReadTS     hlc.Timestamp
	MaxTS      hlc.Timestamp
	ConflictTS hlc.Timestamp
	NodeID     NodeID
	Key        string
}

// Retriable marks the uncertainty error as restartable.
func (*ReadWithinUncertaintyIntervalError) Retriable() {}

// Error implements the error interface.
func (e *ReadWithinUncertaintyIntervalError) Error() string {
	return fmt.Sprintf("mvcc: read within uncertainty interval for key %q on node %s: readTS %s, conflict %s (max %s)",
		e.Key, e.NodeID, e.ReadTS, e.ConflictTS, e.MaxTS)
}

// WriteTooOldError means a transaction tried to commit a write at a timestamp
// not greater than a previously observed read timestamp recorded in the
// timestamp cache. The transaction must restart above ExistingTS.
type WriteTooOldError struct {
	Key        string
	AttemptTS  hlc.Timestamp
	ExistingTS hlc.Timestamp
}

// Retriable marks the timestamp-cache error as restartable.
func (*WriteTooOldError) Retriable() {}

// Error implements the error interface.
func (e *WriteTooOldError) Error() string {
	return fmt.Sprintf("mvcc: write too old for key %q at %s, read observed at %s",
		e.Key, e.AttemptTS, e.ExistingTS)
}

// TransactionAbortedError means the transaction's intents were aborted by a
// higher-priority pusher. The whole attempt must be retried.
type TransactionAbortedError struct {
	TxnID TxnID
}

// Retriable marks the abort as restartable.
func (*TransactionAbortedError) Retriable() {}

// Error implements the error interface.
func (e *TransactionAbortedError) Error() string {
	return fmt.Sprintf("mvcc: transaction %s aborted by conflicting transaction", e.TxnID)
}

// TransactionConflictError means a concurrent transaction holds an intent this
// transaction needs and neither side could be pushed. Restarting resolves it.
type TransactionConflictError struct {
	Key      string
	HolderID TxnID
}

// Retriable marks the conflict as restartable.
func (*TransactionConflictError) Retriable() {}

// Error implements the error interface.
func (e *TransactionConflictError) Error() string {
	return fmt.Sprintf("mvcc: conflict on key %q held by transaction %s", e.Key, e.HolderID)
}

// WriteConflictError means another transaction committed a version of a key
// after this transaction's read snapshot but before its commit. Committing
// would silently overwrite that version (a lost update), so the transaction
// restarts and re-reads the current value.
type WriteConflictError struct {
	Key        string
	ExistingTS hlc.Timestamp
}

// Retriable marks the write-write conflict as restartable.
func (*WriteConflictError) Retriable() {}

// Error implements the error interface.
func (e *WriteConflictError) Error() string {
	return fmt.Sprintf("mvcc: write-write conflict on key %q, newer committed version at %s",
		e.Key, e.ExistingTS)
}
