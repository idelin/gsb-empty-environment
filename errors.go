package bookkeeper

import "errors"

// Sentinel errors returned by the Bookie and client state machines. Callers
// should use errors.Is to test for them because most methods wrap them with
// the ledger or entry identifier that caused the failure.
var (
	// ErrInvalidConfig indicates that the (E, Qw, Qa) tuple is not a valid
	// quorum configuration.
	ErrInvalidConfig = errors.New("bookkeeper: invalid quorum configuration")

	// ErrInvalidLedger indicates malformed ledger metadata, for example a
	// fragment whose ensemble is not the configured size.
	ErrInvalidLedger = errors.New("bookkeeper: invalid ledger metadata")

	// ErrInvalidEntry indicates a negative entry identifier or invalid range.
	ErrInvalidEntry = errors.New("bookkeeper: invalid entry id")

	// ErrNoSuchLedger means that the Bookie has never seen the ledger.
	ErrNoSuchLedger = errors.New("bookkeeper: no such ledger")

	// ErrNoSuchEntry means that the requested entry copy is not stored.
	ErrNoSuchEntry = errors.New("bookkeeper: no such entry")

	// ErrEntryConflict means that an entry id was re-used with different data.
	ErrEntryConflict = errors.New("bookkeeper: entry data conflict")

	// ErrEntryAlreadyConfirmed means that a non-recovery write targeted an id
	// at or below the Bookie's stored LAC.
	ErrEntryAlreadyConfirmed = errors.New("bookkeeper: entry is already confirmed")

	// ErrFenced means that a newer writer has fenced this Bookie copy of the
	// ledger. A write carrying an older fence token must be rejected.
	ErrFenced = errors.New("bookkeeper: ledger is fenced")

	// ErrLedgerClosed means that the ledger has been sealed and no further
	// entries may be written.
	ErrLedgerClosed = errors.New("bookkeeper: ledger is closed")

	// ErrWriterFenced is returned by a Writer that lost a fencing race with a
	// recovering reader. Once observed, the Writer is terminal.
	ErrWriterFenced = errors.New("bookkeeper: writer has been fenced")

	// ErrWriterClosed is returned after Writer.Close, or for unconfirmed
	// writes that were abandoned by Writer.Close.
	ErrWriterClosed = errors.New("bookkeeper: writer is closed")

	// ErrFenceQuorum means that fewer than E-Qw+1 Bookies acknowledged the
	// latest ensemble's FENCE request, so the takeover is not safe.
	ErrFenceQuorum = errors.New("bookkeeper: fencing quorum not reached")

	// ErrRecoveryQuorum means that a readable entry could not be replicated to
	// a full write quorum during recovery.
	ErrRecoveryQuorum = errors.New("bookkeeper: recovery write quorum not reached")

	// ErrRecoveryAmbiguous means that not enough Bookies answered NoSuchEntry
	// and no copy was readable, so a safe truncation point cannot be chosen.
	ErrRecoveryAmbiguous = errors.New("bookkeeper: recovery truncation is ambiguous")

	// ErrInconsistentEntry means that Bookies returned different bytes for the
	// same ledger entry.
	ErrInconsistentEntry = errors.New("bookkeeper: inconsistent entry replicas")

	// ErrNoSpareBookie means that an ensemble change could not find a healthy
	// replacement outside the current ensemble.
	ErrNoSpareBookie = errors.New("bookkeeper: no spare bookie available")

	// ErrTooManyEnsembleChanges protects against a retry loop that never
	// reaches a healthy write quorum.
	ErrTooManyEnsembleChanges = errors.New("bookkeeper: ensemble change limit reached")

	// ErrBookieDown is returned by a memory Bookie that has been marked
	// unavailable. It models a network/storage failure.
	ErrBookieDown = errors.New("bookkeeper: bookie is down")

	// ErrBookieNotFound is returned when a BookieSet does not know a Bookie
	// that appears in an ensemble.
	ErrBookieNotFound = errors.New("bookkeeper: bookie not found")

	// ErrStaleAck means that an acknowledgement does not belong to the
	// currently active ensemble/write set for an entry.
	ErrStaleAck = errors.New("bookkeeper: stale acknowledgement")

	// ErrCloseQuorum means that a ledger could not be closed on enough
	// Bookies.
	ErrCloseQuorum = errors.New("bookkeeper: close quorum not reached")
)
