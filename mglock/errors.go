package mglock

import "errors"

// Sentinel errors returned by the lock manager. Callers should use errors.Is.
var (
	// ErrTxnWounded is returned when a WOUNDED transaction attempts any new
	// lock acquisition or upgrade. Once wounded, a transaction can only
	// Rollback (release all its locks); it can never acquire more locks.
	ErrTxnWounded = errors.New("mglock: transaction has been wounded and must roll back")

	// ErrTxnFinished is returned when a lock operation is attempted on a
	// transaction that has already committed or rolled back.
	ErrTxnFinished = errors.New("mglock: transaction already committed or aborted")

	// ErrNotHeld is returned when releasing or upgrading a resource on which
	// the transaction holds no lock.
	ErrNotHeld = errors.New("mglock: transaction holds no lock on the resource")

	// ErrHierarchy is returned when an ancestry intention rule is violated:
	// an ancestor is missing or held with a too-weak intention mode.
	ErrHierarchy = errors.New("mglock: hierarchy intention constraint violated")

	// ErrDescendantLocks is returned when releasing a lock while the
	// transaction still holds locks on descendants: release must be strictly
	// bottom-up.
	ErrDescendantLocks = errors.New("mglock: cannot release lock while descendant locks remain")

	// ErrInvalidResource is returned for a malformed resource hierarchy
	// (unknown level, missing parent or inconsistent parent level).
	ErrInvalidResource = errors.New("mglock: invalid resource hierarchy")
)
