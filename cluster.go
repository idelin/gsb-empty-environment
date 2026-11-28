package bookkeeper

import (
	"fmt"
	"sync"
)

// Cluster is an in-memory Bookie fleet. It provides both the BookieSet needed
// by the client and fault injection for tests.
type Cluster struct {
	mu           sync.Mutex
	bookies      map[BookieID]*MemoryBookie
	order        []BookieID
	nextLedgerID LedgerID
}

// NewCluster creates a cluster. Bookies are available and ordered exactly as
// supplied, which makes spare selection deterministic.
func NewCluster(ids ...BookieID) *Cluster {
	c := &Cluster{
		bookies: make(map[BookieID]*MemoryBookie),
	}
	for _, id := range ids {
		c.AddBookie(id)
	}
	return c
}

// AddBookie adds a Bookie if it does not already exist and returns it.
func (c *Cluster) AddBookie(id BookieID) *MemoryBookie {
	c.mu.Lock()
	defer c.mu.Unlock()
	if b, ok := c.bookies[id]; ok {
		return b
	}
	b := NewMemoryBookie(id)
	c.bookies[id] = b
	c.order = append(c.order, id)
	return b
}

// MemoryBookie returns the concrete Bookie for id.
func (c *Cluster) MemoryBookie(id BookieID) (*MemoryBookie, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	b, ok := c.bookies[id]
	return b, ok
}

// Bookie implements BookieSet.
func (c *Cluster) Bookie(id BookieID) (Bookie, bool) {
	c.mu.Lock()
	defer c.mu.Unlock()
	b, ok := c.bookies[id]
	if !ok {
		return nil, false
	}
	return b, true
}

// HealthyBookies implements BookieSet and returns available Bookies in
// insertion order.
func (c *Cluster) HealthyBookies() []BookieID {
	c.mu.Lock()
	defer c.mu.Unlock()
	out := make([]BookieID, 0, len(c.order))
	for _, id := range c.order {
		if b := c.bookies[id]; b != nil && b.Up() {
			out = append(out, id)
		}
	}
	return out
}

// SetBookieUp toggles a Bookie's availability.
func (c *Cluster) SetBookieUp(id BookieID, up bool) error {
	b, ok := c.MemoryBookie(id)
	if !ok {
		return fmt.Errorf("%w: %s", ErrBookieNotFound, id)
	}
	b.SetUp(up)
	return nil
}

// CreateLedger allocates a ledger id and opens a Writer. If no ensemble is
// supplied, the first E healthy Bookies are used.
func (c *Cluster) CreateLedger(cfg Config, ensemble ...BookieID) (*Writer, error) {
	return c.CreateLedgerWithOptions(cfg, WriterOptions{}, ensemble...)
}

// CreateLedgerWithOptions is CreateLedger with explicit Writer options, such
// as ManualAcks.
func (c *Cluster) CreateLedgerWithOptions(cfg Config, opts WriterOptions, ensemble ...BookieID) (*Writer, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	if len(ensemble) == 0 {
		healthy := c.HealthyBookies()
		if len(healthy) < cfg.E {
			return nil, fmt.Errorf("%w: need %d healthy bookies, have %d",
				ErrInvalidLedger, cfg.E, len(healthy))
		}
		ensemble = healthy[:cfg.E]
	}
	c.mu.Lock()
	id := c.nextLedgerID
	c.nextLedgerID++
	c.mu.Unlock()
	return c.CreateLedgerWithIDAndOptions(id, cfg, ensemble, opts)
}

// CreateLedgerWithID creates a ledger with an explicit id, which is useful
// when re-opening a previously persisted log.
func (c *Cluster) CreateLedgerWithID(id LedgerID, cfg Config, ensemble []BookieID) (*Writer, error) {
	return c.CreateLedgerWithIDAndOptions(id, cfg, ensemble, WriterOptions{})
}

// CreateLedgerWithIDAndOptions combines an explicit id with Writer options.
func (c *Cluster) CreateLedgerWithIDAndOptions(id LedgerID, cfg Config, ensemble []BookieID, opts WriterOptions) (*Writer, error) {
	if err := cfg.Validate(); err != nil {
		return nil, err
	}
	if len(ensemble) != cfg.E {
		return nil, fmt.Errorf("%w: ensemble has %d bookies, want %d",
			ErrInvalidLedger, len(ensemble), cfg.E)
	}
	seen := make(map[BookieID]struct{}, len(ensemble))
	for _, bid := range ensemble {
		if _, ok := seen[bid]; ok {
			return nil, fmt.Errorf("%w: duplicate bookie %q", ErrInvalidLedger, bid)
		}
		seen[bid] = struct{}{}
		if _, ok := c.MemoryBookie(bid); !ok {
			return nil, fmt.Errorf("%w: %s", ErrBookieNotFound, bid)
		}
	}
	meta := LedgerMetadata{
		LedgerID: id,
		Config:   cfg,
		Fragments: []Fragment{{
			Index:        0,
			FirstEntryID: 0,
			LastEntryID:  -1,
			Ensemble:     append([]BookieID(nil), ensemble...),
		}},
		LastEntryID: -1,
	}
	return NewWriter(meta, c, opts)
}

// OpenReader takes over a ledger. For open ledgers it performs the complete
// fence-and-recover protocol before returning.
func (c *Cluster) OpenReader(meta LedgerMetadata) (*Reader, error) {
	return OpenReader(meta, c)
}
