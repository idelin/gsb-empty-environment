package mvto

import "fmt"

// Timestamp is a monotonically increasing transaction timestamp. Timestamp
// zero is reserved for "no read".
type Timestamp uint64

// TransactionID is a unique transaction identifier. IDs and timestamps are
// allocated from the same monotonic sequence.
type TransactionID uint64

// Status is the lifecycle state of a transaction.
type Status uint8

const (
	// StatusActive means the transaction may execute reads and writes.
	StatusActive Status = iota
	// StatusWaiting means a read is waiting for an uncommitted writer.
	StatusWaiting
	// StatusCommitted means the transaction committed successfully.
	StatusCommitted
	// StatusAborted means the transaction was aborted and its writes were
	// removed.
	StatusAborted
)

func (s Status) String() string {
	switch s {
	case StatusActive:
		return "active"
	case StatusWaiting:
		return "waiting"
	case StatusCommitted:
		return "committed"
	case StatusAborted:
		return "aborted"
	default:
		return fmt.Sprintf("status(%d)", s)
	}
}

// ReadResult describes the version returned by ReadWithInfo.
type ReadResult struct {
	Key       string
	Value     any
	Version   Timestamp // WTS of the version that was read
	Writer    TransactionID
	Committed bool      // whether the version was committed when returned
	RTS       Timestamp // version's RTS after this read
}

// VersionInfo is a snapshot of a version chain entry.
type VersionInfo struct {
	WTS       Timestamp
	RTS       Timestamp
	Writer    TransactionID
	Committed bool
	Value     any
}

// WaitEdge is an edge T -> U in the wait-for graph: T is waiting for U to
// finish.
type WaitEdge struct {
	Waiter     TransactionID
	WaitingFor TransactionID
}

// Stats is a consistent snapshot of engine counters.
type Stats struct {
	TransactionsBegun     int
	TransactionsCommitted int
	TransactionsAborted   int
	Reads                 int
	Writes                int
	ReadWaits             int
	Deadlocks             int
	GCRuns                int
	VersionsPruned        int
	LiveTransactions      int
	LiveVersions          int
	Keys                  int
}
