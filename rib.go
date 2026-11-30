package bgp

import (
	"fmt"
	"net/netip"
	"sort"
	"sync"
)

// RIBKey identifies an Adj-RIB-In entry. ADD-PATH makes PathID an independent
// part of the key, so learning a new path ID cannot displace another path ID
// for the same prefix.
type RIBKey struct {
	Prefix netip.Prefix
	PathID uint32
}

// RIBChange summarizes the effect of one UPDATE on an Adj-RIB-In.
type RIBChange struct {
	Withdrawn int
	Added     int
	Replaced  int
}

// AdjRIBIn is a concurrency-safe Adj-RIB-In for one peer. With ADD-PATH
// enabled, multiple paths for the same prefix coexist by PathID.
type AdjRIBIn struct {
	mu    sync.RWMutex
	paths map[RIBKey]*Path
}

// NewAdjRIBIn creates an empty Adj-RIB-In.
func NewAdjRIBIn() *AdjRIBIn {
	return &AdjRIBIn{paths: make(map[RIBKey]*Path)}
}

// ApplyUpdate applies withdrawals first, then additions/replacements. It is
// atomic: a malformed or looped update leaves the RIB unchanged.
func (r *AdjRIBIn) ApplyUpdate(update *Update, peer PeerInfo) (RIBChange, error) {
	if r == nil {
		return RIBChange{}, fmt.Errorf("%w: nil Adj-RIB-In", ErrMalformedUpdate)
	}
	if update == nil {
		return RIBChange{}, fmt.Errorf("%w: nil UPDATE", ErrMalformedUpdate)
	}

	additions := make([]*Path, 0, len(update.NLRI))
	for _, nlri := range update.NLRI {
		if !nlri.Prefix.IsValid() {
			return RIBChange{}, fmt.Errorf("%w: invalid prefix", ErrInvalidNLRI)
		}
		path, err := BuildPath(nlri.Prefix, nlri.PathID, update.PathAttributes, peer)
		if err != nil {
			return RIBChange{}, err
		}
		additions = append(additions, path)
	}

	r.mu.Lock()
	defer r.mu.Unlock()
	if r.paths == nil {
		r.paths = make(map[RIBKey]*Path)
	}

	var change RIBChange
	for _, nlri := range update.WithdrawnRoutes {
		key := RIBKey{Prefix: nlri.Prefix, PathID: nlri.PathID}
		if _, exists := r.paths[key]; exists {
			delete(r.paths, key)
			change.Withdrawn++
		}
	}
	for _, path := range additions {
		key := RIBKey{Prefix: path.Prefix, PathID: path.PathID}
		if _, exists := r.paths[key]; exists {
			change.Replaced++
		} else {
			change.Added++
		}
		r.paths[key] = clonePath(path)
	}
	return change, nil
}

// Upsert adds or replaces one exact (Prefix, PathID) entry.
func (r *AdjRIBIn) Upsert(path *Path) error {
	if r == nil || path == nil {
		return fmt.Errorf("%w: nil path or Adj-RIB-In", ErrInvalidNLRI)
	}
	if !path.Prefix.IsValid() {
		return fmt.Errorf("%w: invalid prefix", ErrInvalidNLRI)
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	if r.paths == nil {
		r.paths = make(map[RIBKey]*Path)
	}
	r.paths[RIBKey{Prefix: path.Prefix, PathID: path.PathID}] = clonePath(path)
	return nil
}

// Withdraw removes only the exact (Prefix, PathID) entry. Other path IDs for
// the same prefix remain installed.
func (r *AdjRIBIn) Withdraw(prefix netip.Prefix, pathID uint32) bool {
	if r == nil {
		return false
	}
	r.mu.Lock()
	defer r.mu.Unlock()
	key := RIBKey{Prefix: prefix, PathID: pathID}
	if _, exists := r.paths[key]; !exists {
		return false
	}
	delete(r.paths, key)
	return true
}

// Get returns a copied exact (Prefix, PathID) entry.
func (r *AdjRIBIn) Get(prefix netip.Prefix, pathID uint32) (*Path, bool) {
	if r == nil {
		return nil, false
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	path, exists := r.paths[RIBKey{Prefix: prefix, PathID: pathID}]
	if !exists {
		return nil, false
	}
	return clonePath(path), true
}

// ForPrefix returns all path IDs for prefix, sorted by PathID.
func (r *AdjRIBIn) ForPrefix(prefix netip.Prefix) []*Path {
	if r == nil {
		return nil
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	var paths []*Path
	for key, path := range r.paths {
		if key.Prefix == prefix {
			paths = append(paths, clonePath(path))
		}
	}
	sort.Slice(paths, func(i, j int) bool {
		return paths[i].PathID < paths[j].PathID
	})
	return paths
}

// Snapshot returns all installed paths in deterministic (prefix, PathID)
// order.
func (r *AdjRIBIn) Snapshot() []*Path {
	if r == nil {
		return nil
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	paths := make([]*Path, 0, len(r.paths))
	for _, path := range r.paths {
		paths = append(paths, clonePath(path))
	}
	sort.Slice(paths, func(i, j int) bool {
		if comparison := comparePrefix(paths[i].Prefix, paths[j].Prefix); comparison != 0 {
			return comparison < 0
		}
		return paths[i].PathID < paths[j].PathID
	})
	return paths
}

// Len returns the number of installed (Prefix, PathID) entries.
func (r *AdjRIBIn) Len() int {
	if r == nil {
		return 0
	}
	r.mu.RLock()
	defer r.mu.RUnlock()
	return len(r.paths)
}

// Best selects the best path for one prefix across all of its PathIDs.
func (r *AdjRIBIn) Best(prefix netip.Prefix, opts BestPathOptions) (*Path, error) {
	return SelectBest(r.ForPrefix(prefix), opts)
}

func clonePath(path *Path) *Path {
	if path == nil {
		return nil
	}
	out := *path
	out.ASPath = path.ASPath.Clone()
	out.ClusterList = append([]netip.Addr(nil), path.ClusterList...)
	out.Attributes = clonePathAttributes(path.Attributes)
	return &out
}

func comparePrefix(a, b netip.Prefix) int {
	if comparison := a.Addr().Compare(b.Addr()); comparison != 0 {
		return comparison
	}
	switch {
	case a.Bits() < b.Bits():
		return -1
	case a.Bits() > b.Bits():
		return 1
	default:
		return 0
	}
}
