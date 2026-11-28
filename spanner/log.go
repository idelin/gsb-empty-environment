package spanner

import "sync"

// TxnState is the durable state of a transaction on a participant shard.
type TxnState int

const (
	StateActive TxnState = iota
	StatePrepared
	StateCommitted
	StateAborted
)

// Internal atomic transaction states; numeric values mirror TxnState.
const (
	stateActive int32 = iota
	statePrepared
	stateCommitted
	stateAborted
)

// LogRecord is one durable participant record in a StableLog.
type LogRecord struct {
	TxnID     uint64
	State     TxnState
	PrepareTS int64
	CommitTS  int64
	Writes    map[string]string
}

// StableLog simulates a participant's stable storage: records written here
// survive a shard restart (a new Shard built over the same StableLog
// recovers its prepared and committed transactions).
type StableLog struct {
	mu      sync.Mutex
	records map[uint64]LogRecord
}

func NewStableLog() *StableLog {
	return &StableLog{records: make(map[uint64]LogRecord)}
}

// Record durably stores the latest state of a transaction.
func (l *StableLog) Record(r LogRecord) {
	l.mu.Lock()
	defer l.mu.Unlock()
	writes := make(map[string]string, len(r.Writes))
	for k, v := range r.Writes {
		writes[k] = v
	}
	r.Writes = writes
	l.records[r.TxnID] = r
}

// Records returns all durable records, used for restart recovery.
func (l *StableLog) Records() []LogRecord {
	l.mu.Lock()
	defer l.mu.Unlock()
	out := make([]LogRecord, 0, len(l.records))
	for _, r := range l.records {
		out = append(out, r)
	}
	return out
}
