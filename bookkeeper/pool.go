package bookkeeper

import "sync"

// BookiePool is a registry of the bookies available to the cluster.
// Iteration order is deterministic (registration order), which keeps
// spare-bookie allocation reproducible in simulations.
type BookiePool struct {
	mu      sync.RWMutex
	order   []BookieID
	bookies map[BookieID]Bookie
}

// NewBookiePool registers the given bookies in order.
func NewBookiePool(bookies ...Bookie) *BookiePool {
	p := &BookiePool{bookies: make(map[BookieID]Bookie)}
	for _, b := range bookies {
		id := b.ID()
		if _, dup := p.bookies[id]; !dup {
			p.order = append(p.order, id)
		}
		p.bookies[id] = b
	}
	return p
}

// Get returns the bookie with the given ID.
func (p *BookiePool) Get(id BookieID) (Bookie, bool) {
	p.mu.RLock()
	defer p.mu.RUnlock()
	b, ok := p.bookies[id]
	return b, ok
}

// IDs returns all registered bookie IDs in registration order.
func (p *BookiePool) IDs() []BookieID {
	p.mu.RLock()
	defer p.mu.RUnlock()
	return append([]BookieID(nil), p.order...)
}

// Spares returns up to n bookie IDs that are not in exclude, in
// deterministic registration order.
func (p *BookiePool) Spares(exclude map[BookieID]bool, n int) []BookieID {
	p.mu.RLock()
	defer p.mu.RUnlock()
	var out []BookieID
	for _, id := range p.order {
		if exclude[id] {
			continue
		}
		out = append(out, id)
		if len(out) == n {
			break
		}
	}
	return out
}
