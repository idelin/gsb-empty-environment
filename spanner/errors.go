package spanner

import "errors"

var (
	// ErrTxnAborted is returned when an operation is attempted on an
	// aborted transaction (including transactions wounded by Wound-Wait).
	ErrTxnAborted = errors.New("spanner: transaction aborted")
	// ErrTxnCommitted is returned when aborting an already committed
	// transaction.
	ErrTxnCommitted = errors.New("spanner: transaction already committed")
	// ErrTxnNotFound is returned when committing a transaction the
	// participant never prepared.
	ErrTxnNotFound = errors.New("spanner: transaction not found")
	// ErrCoordinatorCrash is returned to the client when the coordinator
	// crashes mid-commit; the transaction outcome is resolved by Recover.
	ErrCoordinatorCrash = errors.New("spanner: coordinator crashed")
	// ErrCommitTSMismatch is returned when a commit is replayed with a
	// different commit timestamp than the durable one.
	ErrCommitTSMismatch = errors.New("spanner: commit timestamp mismatch")
	// ErrPrepareConflict is returned when a prepare is replayed with
	// different writes than the durable prepare record.
	ErrPrepareConflict = errors.New("spanner: conflicting prepare record")
	// ErrTxnFinished is returned when operating on a committed or aborted
	// client transaction handle.
	ErrTxnFinished = errors.New("spanner: transaction already finished")
	// ErrUnknownShard is returned when a key routes to an unregistered
	// shard.
	ErrUnknownShard = errors.New("spanner: unknown shard")
)
