package percolator

import "errors"

var (
	// ErrWriteConflict means that a newer committed write makes the prewrite unsafe.
	ErrWriteConflict = errors.New("percolator: write conflict")
	// ErrLockExists means that the key already has a lock.
	ErrLockExists = errors.New("percolator: lock exists")
	// ErrProtectedRollback means that this start_ts has a rollback protection record.
	ErrProtectedRollback = errors.New("percolator: protected rollback")
	// ErrLockPending means that a non-async lock cannot yet be resolved safely.
	ErrLockPending = errors.New("percolator: lock is pending")
	// ErrLockConflict means that lock metadata is inconsistent or foreign.
	ErrLockConflict = errors.New("percolator: inconsistent lock")
	// ErrNotPrewritten means that commit was attempted before a successful prewrite.
	ErrNotPrewritten = errors.New("percolator: transaction was not prewritten")
	// ErrAlreadyFinalized means that the transaction already committed or rolled back.
	ErrAlreadyFinalized = errors.New("percolator: transaction already finalized")
	// ErrInvalidTimestamp means that a timestamp violates the MVCC ordering rules.
	ErrInvalidTimestamp = errors.New("percolator: invalid timestamp")
	// ErrInvalidTxn means that transaction input is empty or malformed.
	ErrInvalidTxn = errors.New("percolator: invalid transaction")
)
