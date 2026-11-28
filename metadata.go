package bookkeeper

import (
	"fmt"
	"sort"
)

// Fragment is one immutable historical ensemble segment. Entries in
// [FirstEntryID, LastEntryID] were routed using Ensemble. The final fragment
// of an open ledger has LastEntryID == -1 (open-ended).
type Fragment struct {
	Index        int64
	FirstEntryID EntryID
	LastEntryID  EntryID
	Ensemble     []BookieID
}

// OpenEnded reports whether the fragment has no frozen upper bound.
func (f Fragment) OpenEnded() bool { return f.LastEntryID < 0 }

// Covers reports whether entry id belongs to this fragment.
func (f Fragment) Covers(id EntryID) bool {
	if id < f.FirstEntryID {
		return false
	}
	return f.OpenEnded() || id <= f.LastEntryID
}

func (f Fragment) clone() Fragment {
	return Fragment{
		Index:        f.Index,
		FirstEntryID: f.FirstEntryID,
		LastEntryID:  f.LastEntryID,
		Ensemble:     append([]BookieID(nil), f.Ensemble...),
	}
}

// LedgerMetadata is the placement history of a ledger. Ensemble changes append
// a new Fragment starting at the first not-yet-LAC-confirmed entry, so entries
// that were already visible can never be remapped.
type LedgerMetadata struct {
	LedgerID   LedgerID
	Config     Config
	FenceToken uint64
	Closed     bool
	// LastEntryID is meaningful when Closed is true. -1 means an empty ledger.
	LastEntryID EntryID
	Fragments   []Fragment
}

// Clone deep-copies metadata, including every ensemble slice.
func (m LedgerMetadata) Clone() LedgerMetadata {
	out := m
	out.Fragments = make([]Fragment, len(m.Fragments))
	for i := range m.Fragments {
		out.Fragments[i] = m.Fragments[i].clone()
	}
	return out
}

// Validate checks structural invariants of the placement history.
func (m LedgerMetadata) Validate() error {
	if err := m.Config.Validate(); err != nil {
		return err
	}
	if len(m.Fragments) == 0 {
		return fmt.Errorf("%w: no fragments", ErrInvalidLedger)
	}
	if m.Fragments[0].FirstEntryID != 0 {
		return fmt.Errorf("%w: first fragment starts at %d, want 0",
			ErrInvalidLedger, m.Fragments[0].FirstEntryID)
	}
	for i, f := range m.Fragments {
		if f.Index != int64(i) {
			return fmt.Errorf("%w: fragment %d has index %d", ErrInvalidLedger, i, f.Index)
		}
		if len(f.Ensemble) != m.Config.E {
			return fmt.Errorf("%w: fragment %d has %d bookies, want %d",
				ErrInvalidLedger, i, len(f.Ensemble), m.Config.E)
		}
		if f.FirstEntryID < 0 {
			return fmt.Errorf("%w: fragment %d has negative start", ErrInvalidLedger, i)
		}
		seen := make(map[BookieID]struct{}, len(f.Ensemble))
		for _, b := range f.Ensemble {
			if b == "" {
				return fmt.Errorf("%w: fragment %d has empty bookie id", ErrInvalidLedger, i)
			}
			if _, ok := seen[b]; ok {
				return fmt.Errorf("%w: fragment %d repeats bookie %q", ErrInvalidLedger, i, b)
			}
			seen[b] = struct{}{}
		}
		last := i == len(m.Fragments)-1
		if !last {
			if f.LastEntryID < f.FirstEntryID {
				return fmt.Errorf("%w: fragment %d is not sealed", ErrInvalidLedger, i)
			}
			if next := m.Fragments[i+1].FirstEntryID; next != f.LastEntryID+1 {
				return fmt.Errorf("%w: fragment %d ends at %d but next starts at %d",
					ErrInvalidLedger, i, f.LastEntryID, next)
			}
		}
		if last && f.LastEntryID >= 0 && f.LastEntryID < f.FirstEntryID-1 {
			return fmt.Errorf("%w: last fragment has invalid end %d", ErrInvalidLedger, f.LastEntryID)
		}
	}
	if m.Closed {
		if m.LastEntryID < -1 {
			return fmt.Errorf("%w: closed ledger has last entry %d", ErrInvalidLedger, m.LastEntryID)
		}
	}
	return nil
}

// CurrentFragment returns the open-ended tail fragment.
func (m LedgerMetadata) CurrentFragment() (Fragment, bool) {
	if len(m.Fragments) == 0 {
		return Fragment{}, false
	}
	return m.Fragments[len(m.Fragments)-1].clone(), true
}

// FragmentFor returns the exact historical fragment that owns entry id. This
// is the lookup used to read any entry, regardless of how many ensemble
// changes happened afterwards.
func (m LedgerMetadata) FragmentFor(id EntryID) (Fragment, bool) {
	if id < 0 || len(m.Fragments) == 0 {
		return Fragment{}, false
	}
	// Find the last fragment whose start is <= id.
	i := sort.Search(len(m.Fragments), func(i int) bool {
		return m.Fragments[i].FirstEntryID > id
	}) - 1
	if i < 0 {
		return Fragment{}, false
	}
	f := m.Fragments[i]
	if !f.Covers(id) {
		return Fragment{}, false
	}
	return f.clone(), true
}

// WriteSetFor returns the Qw consecutive Bookies for entry id, starting at
// (id % E) inside the owning fragment's ensemble.
func (m LedgerMetadata) WriteSetFor(id EntryID) ([]BookieID, bool) {
	f, ok := m.FragmentFor(id)
	if !ok {
		return nil, false
	}
	ws := RouteEntry(f.Ensemble, id, m.Config.Qw)
	if len(ws) != m.Config.Qw {
		return nil, false
	}
	return ws, true
}

// History returns a deep copy of all fragments.
func (m LedgerMetadata) History() []Fragment {
	out := make([]Fragment, len(m.Fragments))
	for i := range m.Fragments {
		out[i] = m.Fragments[i].clone()
	}
	return out
}

// ChangeEnsemble seals the current fragment at at-1 and installs newEnsemble
// for entries starting at at. It refuses to rewrite any already confirmed
// history.
//
// If at equals the current fragment's first entry (possible when two failures
// happen before the first entry of a new fragment is LAC-confirmed), the
// current ensemble is replaced in place because the intermediate ensemble owns
// no entries.
func (m *LedgerMetadata) ChangeEnsemble(at EntryID, newEnsemble []BookieID) error {
	if m.Closed {
		return fmt.Errorf("%w: cannot change a closed ledger", ErrLedgerClosed)
	}
	if len(m.Fragments) == 0 {
		return fmt.Errorf("%w: no fragments", ErrInvalidLedger)
	}
	if at < 0 {
		return fmt.Errorf("%w: negative ensemble change point", ErrInvalidEntry)
	}
	if len(newEnsemble) != m.Config.E {
		return fmt.Errorf("%w: replacement ensemble has %d bookies, want %d",
			ErrInvalidLedger, len(newEnsemble), m.Config.E)
	}
	seen := make(map[BookieID]struct{}, len(newEnsemble))
	for _, b := range newEnsemble {
		if b == "" {
			return fmt.Errorf("%w: empty bookie id", ErrInvalidLedger)
		}
		if _, ok := seen[b]; ok {
			return fmt.Errorf("%w: duplicate bookie %q", ErrInvalidLedger, b)
		}
		seen[b] = struct{}{}
	}

	current := &m.Fragments[len(m.Fragments)-1]
	if current.LastEntryID >= 0 {
		return fmt.Errorf("%w: current fragment is already sealed", ErrInvalidLedger)
	}
	if at < current.FirstEntryID {
		return fmt.Errorf("%w: ensemble change at %d would rewrite fragment starting at %d",
			ErrInvalidLedger, at, current.FirstEntryID)
	}
	if at == current.FirstEntryID {
		current.Ensemble = append([]BookieID(nil), newEnsemble...)
		return nil
	}

	current.LastEntryID = at - 1
	m.Fragments = append(m.Fragments, Fragment{
		Index:        int64(len(m.Fragments)),
		FirstEntryID: at,
		LastEntryID:  -1,
		Ensemble:     append([]BookieID(nil), newEnsemble...),
	})
	return nil
}

// RouteEntry implements the striped placement rule: the entry starts at
// (id % len(ensemble)) and occupies qw consecutive Bookies, wrapping around
// the ensemble.
func RouteEntry(ensemble []BookieID, id EntryID, qw int) []BookieID {
	if len(ensemble) == 0 || qw <= 0 || qw > len(ensemble) || id < 0 {
		return nil
	}
	start := int(int64(id) % int64(len(ensemble)))
	out := make([]BookieID, qw)
	for i := 0; i < qw; i++ {
		out[i] = ensemble[(start+i)%len(ensemble)]
	}
	return out
}
