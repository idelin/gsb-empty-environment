package mglock

import "sync"

// Level identifies one level of the lock hierarchy. Resources must be locked
// top-down along the Database -> Table -> Page -> Row chain and released
// bottom-up.
type Level uint8

const (
	Database Level = iota
	Table
	Page
	Row
)

// String renders the level name.
func (l Level) String() string {
	switch l {
	case Database:
		return "DATABASE"
	case Table:
		return "TABLE"
	case Page:
		return "PAGE"
	case Row:
		return "ROW"
	default:
		return "Level(?)"
	}
}

// Resource names a node of the lock hierarchy. A Database resource uses the
// empty Parent; every other level must point at its direct parent, and levels
// must increase by exactly one along each parent chain.
type Resource struct {
	Level  Level
	Name   string
	Parent string
}

// TxnState is the lifecycle state of a transaction.
type TxnState uint8

const (
	// Active transactions may acquire, upgrade and release locks.
	Active TxnState = iota
	// Wounded transactions have been aborted by an older transaction; only
	// Rollback remains available to them.
	Wounded
	// Committed transactions finished successfully.
	Committed
	// Aborted transactions finished via rollback (including wounded ones).
	Aborted
)

// String renders the state name.
func (s TxnState) String() string {
	switch s {
	case Active:
		return "ACTIVE"
	case Wounded:
		return "WOUNDED"
	case Committed:
		return "COMMITTED"
	case Aborted:
		return "ABORTED"
	default:
		return "TxnState(?)"
	}
}

// Transaction is a single lock-owning client of the Manager. Its timestamp is
// globally unique and monotonically increasing: smaller ts means older and
// therefore higher priority under Wound-Wait.
type Transaction struct {
	owner *Manager
	ts    uint64
	state TxnState

	// Resources currently locked by this transaction, keyed by resource name.
	held map[string]Mode
}

// TS returns the transaction's unique monotonic timestamp.
func (t *Transaction) TS() uint64 { return t.ts }

// State returns the current lifecycle state.
func (t *Transaction) State() TxnState { return t.state }

// HeldMode reports the mode this transaction holds on the named resource and
// whether it holds any lock there.
//
// The map backing a transaction is owned by the manager mutex; this accessor
// takes that lock so it is safe to call concurrently with wounding. Internal
// manager code that already holds the lock reads t.held directly instead.
func (t *Transaction) HeldMode(resource string) (Mode, bool) {
	t.owner.mu.Lock()
	defer t.owner.mu.Unlock()
	mode, ok := t.held[resource]
	return mode, ok
}

// waitRequest is one queued (or just-arrived) lock request parked on a
// resource node.
type waitRequest struct {
	txn     *Transaction
	mode    Mode
	upgrade bool
	notify  chan error
	done    bool
}

// resourceNode is the per-resource lock state.
type resourceNode struct {
	res     Resource
	holders map[*Transaction]Mode
	waiters []*waitRequest
}

// Manager is a concurrency-safe multi-granularity Wound-Wait lock manager.
// A single internal mutex serializes every state transition; request
// goroutines block on per-request channels while waiting, never while holding
// the mutex, so the lock manager itself can never deadlock internally.
type Manager struct {
	mu     sync.Mutex
	nextTS uint64
	txns   map[*Transaction]struct{}
	nodes  map[string]*resourceNode
}

// NewManager creates an empty lock manager.
func NewManager() *Manager {
	return &Manager{
		nextTS: 1,
		txns:   make(map[*Transaction]struct{}),
		nodes:  make(map[string]*resourceNode),
	}
}

// Begin starts a transaction with a fresh globally unique monotonic timestamp.
func (m *Manager) Begin() *Transaction {
	m.mu.Lock()
	defer m.mu.Unlock()
	txn := &Transaction{
		owner: m,
		ts:    m.nextTS,
		state: Active,
		held:  make(map[string]Mode),
	}
	m.nextTS++
	m.txns[txn] = struct{}{}
	return txn
}
