package mvcc

import "errors"

var (
	// ErrSerializationFailure reports that the transaction was aborted (or that
	// its commit was rejected) by SSI conflict detection.
	ErrSerializationFailure = errors.New("mvcc: serialization failure")

	// ErrWriteConflict reports a first-committer-wins write/write conflict.
	ErrWriteConflict = errors.New("mvcc: write conflict")

	// ErrKeyNotFound is returned by reads and by updates/deletes of absent rows.
	ErrKeyNotFound = errors.New("mvcc: key not found")

	// ErrKeyExists is returned by Insert when the key is already present.
	ErrKeyExists = errors.New("mvcc: key already exists")

	// ErrTransactionAborted is returned after an explicit Abort/Rollback.
	ErrTransactionAborted = errors.New("mvcc: transaction aborted")

	// ErrTransactionCommitted is returned after Commit.
	ErrTransactionCommitted = errors.New("mvcc: transaction already committed")

	// ErrClosed is returned after the database has been closed.
	ErrClosed = errors.New("mvcc: database closed")

	// ErrNilValue rejects a nil value. A nil value is ambiguous with a missing
	// row and would make Scan/Get semantics unnecessarily surprising.
	ErrNilValue = errors.New("mvcc: nil value")

	// ErrReadOnly is returned when a write is attempted in a transaction
	// created with ReadOnly set.
	ErrReadOnly = errors.New("mvcc: read-only transaction")

	// ErrTypeMismatch is returned by typed convenience accessors.
	ErrTypeMismatch = errors.New("mvcc: value has unexpected type")
)

// Short aliases used by some embedded-database APIs.
var (
	ErrSerialization = ErrSerializationFailure
	ErrConflict      = ErrWriteConflict
	ErrNotFound      = ErrKeyNotFound
	ErrExists        = ErrKeyExists
)
