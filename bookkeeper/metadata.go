package bookkeeper

import (
	"errors"
	"fmt"
	"sync"
)

// LedgerID identifies a single ledger (one distributed log stream).
type LedgerID int64

// BookieID identifies a storage node.
type BookieID string

// LedgerState is the lifecycle state of a ledger.
type LedgerState int

const (
	// StateOpen means a writer actively appends to the ledger.
	StateOpen LedgerState = iota
	// StateInRecovery means a recovery process has fenced the ledger.
	StateInRecovery
	// StateClosed means the ledger tail is sealed at LastEntryID.
	StateClosed
)

func (s LedgerState) String() string {
	switch s {
	case StateOpen:
		return "OPEN"
	case StateInRecovery:
		return "IN_RECOVERY"
	case StateClosed:
		return "CLOSED"
	}
	return "UNKNOWN"
}

// Fragment is a contiguous entry range mapped to one ensemble. The
// fragment covers entries [FirstEntryID, nextFragment.FirstEntryID).
type Fragment struct {
	FirstEntryID int64
	Ensemble     []BookieID
}

// LedgerMetadata is the versioned, CAS-updated ledger descriptor.
type LedgerMetadata struct {
	LedgerID     LedgerID
	EnsembleSize int
	WriteQuorum  int
	AckQuorum    int
	State        LedgerState
	LastEntryID  int64 // only meaningful when State == StateClosed
	Fragments    []Fragment
	Version      int64
}

func (m *LedgerMetadata) clone() *LedgerMetadata {
	c := *m
	c.Fragments = make([]Fragment, len(m.Fragments))
	for i, f := range m.Fragments {
		c.Fragments[i] = Fragment{
			FirstEntryID: f.FirstEntryID,
			Ensemble:     append([]BookieID(nil), f.Ensemble...),
		}
	}
	return &c
}

// FragmentFor returns the fragment containing entryID, or nil.
func (m *LedgerMetadata) FragmentFor(entryID int64) *Fragment {
	var best *Fragment
	for i := range m.Fragments {
		if m.Fragments[i].FirstEntryID <= entryID {
			best = &m.Fragments[i]
			continue
		}
		break
	}
	return best
}

var (
	// ErrNoSuchLedger is returned when the ledger ID is unknown.
	ErrNoSuchLedger = errors.New("bookkeeper: no such ledger")
	// ErrVersionConflict signals a lost CAS race: the metadata was
	// modified (e.g. fenced by a recovery process) since it was read.
	ErrVersionConflict = errors.New("bookkeeper: metadata version conflict")
)

// MetadataStore stores versioned ledger metadata with CAS updates.
type MetadataStore interface {
	// Create persists a new ledger, assigning its ID and version 0.
	Create(meta *LedgerMetadata) (*LedgerMetadata, error)
	// Read returns a consistent snapshot of the ledger metadata.
	Read(id LedgerID) (*LedgerMetadata, error)
	// CompareAndSwap applies mutate only if the stored version still
	// equals expectedVersion, then bumps the version. It returns
	// ErrVersionConflict when the versions differ.
	CompareAndSwap(id LedgerID, expectedVersion int64, mutate func(*LedgerMetadata) error) (*LedgerMetadata, error)
}

// InMemoryMetadataStore is a deterministic, goroutine-safe MetadataStore.
type InMemoryMetadataStore struct {
	mu      sync.Mutex
	nextID  LedgerID
	ledgers map[LedgerID]*LedgerMetadata
}

// NewInMemoryMetadataStore creates an empty store.
func NewInMemoryMetadataStore() *InMemoryMetadataStore {
	return &InMemoryMetadataStore{ledgers: make(map[LedgerID]*LedgerMetadata)}
}

// Create implements MetadataStore.
func (s *InMemoryMetadataStore) Create(meta *LedgerMetadata) (*LedgerMetadata, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	id := s.nextID
	s.nextID++
	c := meta.clone()
	c.LedgerID = id
	c.Version = 0
	s.ledgers[id] = c
	return c.clone(), nil
}

// Read implements MetadataStore.
func (s *InMemoryMetadataStore) Read(id LedgerID) (*LedgerMetadata, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	m, ok := s.ledgers[id]
	if !ok {
		return nil, ErrNoSuchLedger
	}
	return m.clone(), nil
}

// CompareAndSwap implements MetadataStore.
func (s *InMemoryMetadataStore) CompareAndSwap(id LedgerID, expectedVersion int64, mutate func(*LedgerMetadata) error) (*LedgerMetadata, error) {
	s.mu.Lock()
	defer s.mu.Unlock()
	cur, ok := s.ledgers[id]
	if !ok {
		return nil, ErrNoSuchLedger
	}
	if cur.Version != expectedVersion {
		return nil, fmt.Errorf("%w: expected version %d, found %d", ErrVersionConflict, expectedVersion, cur.Version)
	}
	next := cur.clone()
	if err := mutate(next); err != nil {
		return nil, err
	}
	next.Version++
	s.ledgers[id] = next
	return next.clone(), nil
}
