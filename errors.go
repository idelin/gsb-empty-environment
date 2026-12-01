package ssi

import (
	"errors"
	"fmt"
)

var (
	// ErrClosed is returned when the engine has been closed.
	ErrClosed = errors.New("ssi: engine is closed")
	// ErrTxDone is returned when an operation is used after Commit or Rollback.
	ErrTxDone = errors.New("ssi: transaction has already finished")
	// ErrTxAborted is returned for operations on a transaction aborted by SSI.
	ErrTxAborted = errors.New("ssi: transaction was aborted by SSI")
	// ErrWriteConflict is returned when first-committer-wins MVCC validation fails.
	ErrWriteConflict = errors.New("ssi: write-write conflict")
	// ErrSerializationFailure is the SSI dangerous-structure abort.
	ErrSerializationFailure = errors.New("ssi: serialization failure due to rw-antidependency structure")
	// ErrNotFound is returned by Get when the key is absent or deleted.
	ErrNotFound = errors.New("ssi: key not found")
)

// ConflictError describes an aborted transaction and the SSI structure that
// caused the abort.
type ConflictError struct {
	TxID      uint64
	Reason    string
	Structure []uint64
	cause     error
}

func (e *ConflictError) Error() string {
	if e == nil {
		return "ssi: conflict"
	}
	message := fmt.Sprintf("ssi: transaction %d conflict: %s", e.TxID, e.Reason)
	if e.cause != nil {
		message += ": " + e.cause.Error()
	}
	return message
}

// Unwrap exposes the sentinel error for errors.Is.
func (e *ConflictError) Unwrap() error {
	return e.cause
}

func newSerializationConflict(txID uint64, structure []uint64, reason string) *ConflictError {
	return &ConflictError{
		TxID:      txID,
		Reason:    reason,
		Structure: append([]uint64(nil), structure...),
		cause:     ErrSerializationFailure,
	}
}

func newWriteConflict(txID uint64, key string) *ConflictError {
	return &ConflictError{
		TxID:   txID,
		Reason: fmt.Sprintf("key %q was committed after the transaction snapshot", key),
		cause:  ErrWriteConflict,
	}
}
