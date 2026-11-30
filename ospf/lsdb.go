package ospf

import "sort"

// ReceiveOutcome reports what an LSDB did with a received LSA instance.
type ReceiveOutcome int

const (
	// ReceiveAccepted installs or replaces the database entry.
	ReceiveAccepted ReceiveOutcome = iota
	// ReceiveDuplicate matches an instance already present.
	ReceiveDuplicate
	// ReceiveOlder is discarded because a newer instance is present.
	ReceiveOlder
	// ReceiveDropped is a MaxAge instance for an unknown LSA.
	ReceiveDropped
)

// LSDB is the per-area link state database. It is driven by a virtual
// monotonic clock (seconds) so behavior is fully deterministic and does not
// depend on wall-clock time.
type LSDB struct {
	now   uint64
	store map[LSAKey]*LSA
}

// NewLSDB creates an empty database at virtual time zero.
func NewLSDB() *LSDB {
	return &LSDB{store: make(map[LSAKey]*LSA)}
}

// Now returns the current virtual time in seconds.
func (d *LSDB) Now() uint64 { return d.now }

// SetNow assigns the virtual clock. It must not move backwards.
func (d *LSDB) SetNow(t uint64) {
	if t < d.now {
		panic("ospf: virtual clock cannot move backwards")
	}
	d.now = t
}

// Receive applies RFC 2328 §13 LSA reception/flooding logic.
//
// A MaxAge instance for an unknown LSA is dropped (§14); otherwise the
// §13.1 comparator decides whether the candidate is accepted, duplicates the
// current instance, or is stale. The database stores its own copy.
func (d *LSDB) Receive(l *LSA) ReceiveOutcome {
	key := l.Key()
	current, ok := d.store[key]
	if !ok {
		if l.Header.Age == MaxAge {
			return ReceiveDropped
		}
		d.store[key] = cloneLSA(l)
		return ReceiveAccepted
	}

	switch CompareLSA(l, current) {
	case FreshnessNewer:
		d.store[key] = cloneLSA(l)
		return ReceiveAccepted
	case FreshnessOlder:
		return ReceiveOlder
	default:
		return ReceiveDuplicate
	}
}

// Advance moves the virtual clock forward by seconds and ages every LSA.
// LSAs whose age reaches MaxAge are held in the database but flagged as
// withdrawn and excluded from SPF; the returned slice lists exactly those
// LSAs that crossed into MaxAge during this tick and must be reflooded as
// flush advertisements (RFC 2328 §14).
func (d *LSDB) Advance(seconds uint16) []*LSA {
	d.now += uint64(seconds)
	var flushed []*LSA

	keys := make([]LSAKey, 0, len(d.store))
	for key := range d.store {
		keys = append(keys, key)
	}
	sort.Slice(keys, func(i, j int) bool { return keyLess(keys[i], keys[j]) })

	for _, key := range keys {
		l := d.store[key]
		if l.Header.Age >= MaxAge {
			continue
		}
		elapsed := uint32(l.Header.Age) + uint32(seconds)
		if elapsed >= uint32(MaxAge) {
			l.Header.Age = MaxAge
			flushed = append(flushed, cloneLSA(l))
		} else {
			l.Header.Age = uint16(elapsed)
		}
	}
	return flushed
}

// Flush explicitly sets an LSA to MaxAge, modeling a locally originated
// flush. It returns false when the LSA is absent; otherwise the withdrawn
// instance is returned (and would be reflooded by the protocol).
func (d *LSDB) Flush(key LSAKey) (*LSA, bool) {
	l, ok := d.store[key]
	if !ok {
		return nil, false
	}
	l.Header.Age = MaxAge
	return cloneLSA(l), true
}

// Remove deletes an entry entirely, e.g. after its MaxAge flush has been
// acknowledged across the domain.
func (d *LSDB) Remove(key LSAKey) bool {
	if _, ok := d.store[key]; !ok {
		return false
	}
	delete(d.store, key)
	return true
}

// Get returns a copy of the LSA identified by key.
func (d *LSDB) Get(key LSAKey) (*LSA, bool) {
	l, ok := d.store[key]
	if !ok {
		return nil, false
	}
	return cloneLSA(l), true
}

// IsWithdrawn reports whether a present LSA has aged to MaxAge.
func (d *LSDB) IsWithdrawn(key LSAKey) bool {
	l, ok := d.store[key]
	return ok && l.Header.Age == MaxAge
}

// All returns deterministic, key-ordered copies of every stored LSA,
// including MaxAge (withdrawn) instances.
func (d *LSDB) All() []*LSA {
	keys := make([]LSAKey, 0, len(d.store))
	for key := range d.store {
		keys = append(keys, key)
	}
	sort.Slice(keys, func(i, j int) bool { return keyLess(keys[i], keys[j]) })

	out := make([]*LSA, 0, len(keys))
	for _, key := range keys {
		out = append(out, cloneLSA(d.store[key]))
	}
	return out
}

// Active returns deterministic, key-ordered copies of every LSA that has
// not reached MaxAge. Only active LSAs participate in SPF calculation.
func (d *LSDB) Active() []*LSA {
	all := d.All()
	out := all[:0:0]
	for _, l := range all {
		if l.Header.Age < MaxAge {
			out = append(out, l)
		}
	}
	return out
}

// Len reports the number of stored entries, including withdrawn LSAs.
func (d *LSDB) Len() int { return len(d.store) }

func keyLess(a, b LSAKey) bool {
	if a.Type != b.Type {
		return a.Type < b.Type
	}
	if a.LSID != b.LSID {
		return a.LSID < b.LSID
	}
	return uint32(a.AdvRouter) < uint32(b.AdvRouter)
}

func cloneLSA(l *LSA) *LSA {
	cp := *l
	if l.Router != nil {
		router := *l.Router
		if l.Router.Links != nil {
			router.Links = append([]RouterLink(nil), l.Router.Links...)
		}
		cp.Router = &router
	}
	if l.Network != nil {
		network := *l.Network
		if l.Network.Attached != nil {
			network.Attached = append([]RouterID(nil), l.Network.Attached...)
		}
		cp.Network = &network
	}
	if l.Summary != nil {
		summary := *l.Summary
		cp.Summary = &summary
	}
	if l.External != nil {
		external := *l.External
		cp.External = &external
	}
	return &cp
}
