package mvcc

import "errors"

var (
	// ErrCompacted is returned when a revision no longer exists because it
	// has been compacted away.
	ErrCompacted = errors.New("mvcc: required revision has been compacted")
	// ErrFutureRev is returned when a revision is greater than the current
	// store revision.
	ErrFutureRev = errors.New("mvcc: required revision is a future revision")
	// ErrRevisionNotFound is returned when a key has no revision visible at
	// the requested point in time.
	ErrRevisionNotFound = errors.New("mvcc: revision not found")
	// ErrEmptyKey is returned when an operation is missing its key.
	ErrEmptyKey = errors.New("mvcc: key is not provided")
	// ErrLeaseNotFound is returned when attaching to or revoking an unknown
	// lease.
	ErrLeaseNotFound = errors.New("mvcc: lease not found")
	// ErrWatcherNotFound is returned when operating on an unknown watcher.
	ErrWatcherNotFound = errors.New("mvcc: watcher not found")
)
