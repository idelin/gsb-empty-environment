package mvto

import (
	"errors"
	"fmt"
)

var (
	// ErrNotFound is returned when a key has no version visible to the
	// transaction.
	ErrNotFound = errors.New("mvto: key not found")

	// ErrAborted identifies a transaction that was aborted.
	ErrAborted = errors.New("mvto: transaction aborted")

	// ErrConflict is the cause stored when a write is rejected because it
	// would invalidate a read with a later timestamp. It also matches
	// errors.Is(err, ErrAborted).
	ErrConflict = fmt.Errorf("%w: write conflicts with a later read", ErrAborted)

	// ErrDeadlock is the cause stored when a transaction is chosen to break
	// a cycle in the wait-for graph. It also matches errors.Is(err,
	// ErrAborted).
	ErrDeadlock = fmt.Errorf("%w: cycle in commit wait graph", ErrAborted)

	// ErrReadOnly is returned when a read-only transaction attempts a write.
	ErrReadOnly = errors.New("mvto: transaction is read-only")

	// ErrTxDone is returned when an operation is attempted on a transaction
	// that has already committed.
	ErrTxDone = errors.New("mvto: transaction already committed")

	// ErrBusy is returned when a transaction is used by more than one
	// operation at a time.
	ErrBusy = errors.New("mvto: transaction is already waiting")
)
