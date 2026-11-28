package mvcc

import (
	"fmt"
	"sort"
)

// TxnID identifies a transaction. IDs are allocated monotonically when a
// transaction begins.
type TxnID uint64

// TransactionID and XID are aliases for TxnID.
type TransactionID = TxnID
type XID = TxnID

// TxnStatus is the externally visible lifecycle state of a transaction.
type TxnStatus string

// Status and State are aliases for TxnStatus.
type Status = TxnStatus
type State = TxnStatus

const (
	StatusActive    TxnStatus = "ACTIVE"
	StatusCommitted TxnStatus = "COMMITTED"
	StatusAborted   TxnStatus = "ABORTED"

	TxnActive          = StatusActive
	TxnCommitted       = StatusCommitted
	TxnAborted         = StatusAborted
	TxnStatusActive    = StatusActive
	TxnStatusCommitted = StatusCommitted
	TxnStatusAborted   = StatusAborted

	ACTIVE    = StatusActive
	COMMITTED = StatusCommitted
	ABORTED   = StatusAborted
)

func (s TxnStatus) String() string { return string(s) }

// Snapshot is the fixed MVCC snapshot captured by Begin. XMin is the oldest
// transaction that was active when the snapshot was taken, XMax is the first
// transaction ID that had not yet been allocated, and Active contains the
// concurrent transactions visible as active to the new transaction (the new
// transaction itself is not included in Active).
//
// MaxCommitSeq is the internal visibility cutoff. A committed version is visible
// to this snapshot exactly when its commit sequence is <= MaxCommitSeq.
type Snapshot struct {
	XMin         TxnID
	XMax         TxnID
	Active       map[TxnID]struct{}
	ActiveIDs    []TxnID
	MaxCommitSeq uint64
}

// Clone returns a deep copy of the snapshot.
func (s Snapshot) Clone() Snapshot {
	c := s
	c.Active = make(map[TxnID]struct{}, len(s.Active))
	for id := range s.Active {
		c.Active[id] = struct{}{}
	}
	c.ActiveIDs = append([]TxnID(nil), s.ActiveIDs...)
	return c
}

// KV is a row returned by Scan. Values are copied for byte slices at the storage
// boundary.
type KV struct {
	Key   string
	Value any
}

// Row is an alias for KV.
type Row = KV

// LockKind distinguishes a row-level SIREAD lock from a range predicate lock.
type LockKind uint8

const (
	LockPoint LockKind = iota + 1
	LockRange
	LockAll
)

func (k LockKind) String() string {
	switch k {
	case LockPoint:
		return "POINT"
	case LockRange:
		return "RANGE"
	case LockAll:
		return "ALL"
	default:
		return "UNKNOWN"
	}
}

// SIREADLock is a predicate read lock. For LockPoint only Key is meaningful.
// For LockRange the half-open interval [Start, End) is locked.
type SIREADLock struct {
	Kind  LockKind
	Key   string
	Start string
	End   string
}

// Predicate is an alias for SIREADLock.
type Predicate = SIREADLock

// Matches reports whether a write to key is covered by the SIREAD lock.
func (l SIREADLock) Matches(key string) bool {
	switch l.Kind {
	case LockPoint:
		return key == l.Key
	case LockRange:
		return key >= l.Start && key < l.End
	case LockAll:
		return true
	default:
		return false
	}
}

func (l SIREADLock) String() string {
	if l.Kind == LockPoint {
		return fmt.Sprintf("point(%q)", l.Key)
	}
	if l.Kind == LockAll {
		return "all-keys"
	}
	return fmt.Sprintf("range[%q,%q)", l.Start, l.End)
}

// TxnInfo is an immutable diagnostic view of a transaction.
type TxnInfo struct {
	ID           TxnID
	Status       TxnStatus
	ReadOnly     bool
	CommitSeq    uint64
	Snapshot     Snapshot
	InConflicts  []TxnID // other --rw--> this
	OutConflicts []TxnID // this --rw--> other
	SIREADLocks  []SIREADLock
	WriteKeys    []string
	Err          error
}

// Stats is a point-in-time summary of the engine.
type Stats struct {
	ActiveTransactions    int
	CommittedTransactions int
	AbortedTransactions   int
	SIREADLocks           int
	ConflictEdges         int
	Rows                  int
	Versions              int
	CommitSeq             uint64
	SafeSnapshotSeq       uint64
}

func sortedTxnIDs(set map[TxnID]struct{}) []TxnID {
	ids := make([]TxnID, 0, len(set))
	for id := range set {
		ids = append(ids, id)
	}
	sort.Slice(ids, func(i, j int) bool { return ids[i] < ids[j] })
	return ids
}
