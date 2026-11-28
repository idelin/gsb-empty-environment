package iceberg

import "errors"

var (
	// ErrValidationConflict indicates that an optimistic commit cannot be
	// safely rebased onto a concurrent commit.
	ErrValidationConflict = errors.New("iceberg: validation conflict")
	ErrTableNotFound      = errors.New("iceberg: table not found")
	ErrTableExists        = errors.New("iceberg: table already exists")
	ErrInvalidMetadata    = errors.New("iceberg: invalid metadata")
	ErrSchema             = errors.New("iceberg: schema error")
	ErrNoSuchSnapshot     = errors.New("iceberg: snapshot not found")
	ErrNoSuchRef          = errors.New("iceberg: snapshot ref not found")
	ErrDataFile           = errors.New("iceberg: invalid data file")
)

// ConflictError describes the boundary that prevented a rebase.
type ConflictError struct {
	Operation string
	Reason    string
}

func (e *ConflictError) Error() string {
	if e.Operation == "" {
		return "iceberg: validation conflict: " + e.Reason
	}
	return "iceberg: validation conflict in " + e.Operation + ": " + e.Reason
}

func (e *ConflictError) Unwrap() error { return ErrValidationConflict }

func conflict(op, reason string) error {
	return &ConflictError{Operation: op, Reason: reason}
}
