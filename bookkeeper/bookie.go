package bookkeeper

import (
	"errors"
	"sync"
)

var (
	// ErrNoSuchEntry is returned by a bookie that positively knows it
	// does not hold the requested entry. This explicit negative answer
	// is what allows recovery to apply the Qw-Qa+1 pigeonhole rule.
	ErrNoSuchEntry = errors.New("bookkeeper: no such entry")
	// ErrBookieFenced is returned when a fenced ledger receives a
	// regular (non-recovery) write.
	ErrBookieFenced = errors.New("bookkeeper: ledger is fenced on this bookie")
	// ErrBookieDown is returned by an unreachable/crashed bookie.
	ErrBookieDown = errors.New("bookkeeper: bookie is down")
	// errInjectedAddFault is an injected add failure (fault injection).
	errInjectedAddFault = errors.New("bookkeeper: injected add fault")
)

// Bookie is the storage-node abstraction used by the protocol.
type Bookie interface {
	ID() BookieID
	// AddEntry stores data for (ledger, entryID); lac is the writer's
	// current Last Add Confirmed, piggybacked on every write.
	AddEntry(ledger LedgerID, entryID int64, lac int64, data []byte) error
	// ReadEntry returns the stored payload or ErrNoSuchEntry.
	ReadEntry(ledger LedgerID, entryID int64) ([]byte, error)
	// Fence fences the ledger (rejecting further regular writes) and
	// returns the bookie's current LAC for the ledger.
	Fence(ledger LedgerID) (int64, error)
	// ReadLAC returns the bookie's current LAC for the ledger.
	ReadLAC(ledger LedgerID) (int64, error)
}

// RecoveryBookie is optionally implemented by bookies that accept
// recovery writes, which bypass the fence (mirroring BookKeeper's
// recovery-add path). Ledger recovery uses it to restore under
// replicated entries on fenced bookies.
type RecoveryBookie interface {
	RecoveryAdd(ledger LedgerID, entryID int64, lac int64, data []byte) error
}

// SimBookie is an in-memory Bookie with deterministic fault injection.
type SimBookie struct {
	mu       sync.Mutex
	id       BookieID
	entries  map[LedgerID]map[int64][]byte
	lac      map[LedgerID]int64
	fenced   map[LedgerID]bool
	down     bool
	failAdds bool

	// AfterFence, when set, runs synchronously after a successful
	// Fence call. It is a test hook used to model a bookie that
	// crashes between fencing and the subsequent recovery reads.
	AfterFence func()
}

// NewSimBookie creates a simulated bookie.
func NewSimBookie(id BookieID) *SimBookie {
	return &SimBookie{
		id:      id,
		entries: make(map[LedgerID]map[int64][]byte),
		lac:     make(map[LedgerID]int64),
		fenced:  make(map[LedgerID]bool),
	}
}

// ID implements Bookie.
func (b *SimBookie) ID() BookieID { return b.id }

// SetDown simulates a crash (true) or a restart (false).
func (b *SimBookie) SetDown(down bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.down = down
}

// SetFailAdds makes regular AddEntry calls fail with an injected fault.
func (b *SimBookie) SetFailAdds(fail bool) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.failAdds = fail
}

// IsFenced reports whether the ledger is fenced on this bookie.
func (b *SimBookie) IsFenced(ledger LedgerID) bool {
	b.mu.Lock()
	defer b.mu.Unlock()
	return b.fenced[ledger]
}

// AddEntry implements Bookie.
func (b *SimBookie) AddEntry(ledger LedgerID, entryID int64, lac int64, data []byte) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.down {
		return ErrBookieDown
	}
	if b.failAdds {
		return errInjectedAddFault
	}
	if b.fenced[ledger] {
		return ErrBookieFenced
	}
	b.putLocked(ledger, entryID, lac, data)
	return nil
}

// RecoveryAdd implements RecoveryBookie: it bypasses the fence so a
// recovery process can restore entries on bookies it has fenced.
func (b *SimBookie) RecoveryAdd(ledger LedgerID, entryID int64, lac int64, data []byte) error {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.down {
		return ErrBookieDown
	}
	b.putLocked(ledger, entryID, lac, data)
	return nil
}

func (b *SimBookie) putLocked(ledger LedgerID, entryID int64, lac int64, data []byte) {
	m := b.entries[ledger]
	if m == nil {
		m = make(map[int64][]byte)
		b.entries[ledger] = m
	}
	m[entryID] = append([]byte(nil), data...)
	if lac > b.lac[ledger] || !b.hasLACLocked(ledger) {
		b.lac[ledger] = lac
	}
}

func (b *SimBookie) hasLACLocked(ledger LedgerID) bool {
	_, ok := b.lac[ledger]
	return ok
}

// ReadEntry implements Bookie.
func (b *SimBookie) ReadEntry(ledger LedgerID, entryID int64) ([]byte, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.down {
		return nil, ErrBookieDown
	}
	data, ok := b.entries[ledger][entryID]
	if !ok {
		return nil, ErrNoSuchEntry
	}
	return append([]byte(nil), data...), nil
}

// Fence implements Bookie.
func (b *SimBookie) Fence(ledger LedgerID) (int64, error) {
	b.mu.Lock()
	if b.down {
		b.mu.Unlock()
		return -1, ErrBookieDown
	}
	b.fenced[ledger] = true
	lac, ok := b.lac[ledger]
	b.mu.Unlock()
	if !ok {
		lac = -1
	}
	if b.AfterFence != nil {
		b.AfterFence()
	}
	return lac, nil
}

// ReadLAC implements Bookie.
func (b *SimBookie) ReadLAC(ledger LedgerID) (int64, error) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if b.down {
		return -1, ErrBookieDown
	}
	lac, ok := b.lac[ledger]
	if !ok {
		return -1, nil
	}
	return lac, nil
}
