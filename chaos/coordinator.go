package chaos

import (
	"sort"
	"sync"
)

// activeLease is the registered resource footprint of one running experiment.
type activeLease struct {
	runID     string
	targetIDs map[string]struct{}
	domains   map[string]struct{}
}

// Coordinator is the platform-wide mutual-exclusion fence. Every Engine owns
// one Coordinator (or shares an explicitly injected one), and Acquire
// atomically checks and registers the target-ID and failure-domain footprint
// of a run against all active runs.
type Coordinator struct {
	mu     sync.Mutex
	active map[string]*activeLease
}

// NewCoordinator creates an empty coordination fence.
func NewCoordinator() *Coordinator {
	return &Coordinator{active: make(map[string]*activeLease)}
}

// Lease represents a held coordination slot. Release is idempotent.
type Lease struct {
	coordinator *Coordinator
	runID       string
	once        sync.Once
}

// Release frees the slot so later experiments may use the resources.
func (l *Lease) Release() {
	l.once.Do(func() {
		l.coordinator.release(l.runID)
	})
}

// Acquire checks the proposed footprint against active runs and registers it
// atomically. It returns *OverlapError when any target ID or fault domain is
// shared with an active experiment.
func (c *Coordinator) Acquire(runID string, targets []Target) (*Lease, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	targetIDs := make(map[string]struct{}, len(targets))
	domains := make(map[string]struct{}, len(targets))
	for _, target := range targets {
		targetIDs[target.ID] = struct{}{}
		domains[target.Domain()] = struct{}{}
	}

	conflictingTargets := make(map[string]struct{})
	conflictingDomains := make(map[string]struct{})
	activeRunID := ""
	for _, lease := range c.active {
		for id := range targetIDs {
			if _, overlap := lease.targetIDs[id]; overlap {
				conflictingTargets[id] = struct{}{}
				activeRunID = lease.runID
			}
		}
		for domain := range domains {
			if _, overlap := lease.domains[domain]; overlap {
				conflictingDomains[domain] = struct{}{}
				activeRunID = lease.runID
			}
		}
	}

	if len(conflictingTargets) > 0 || len(conflictingDomains) > 0 {
		return nil, &OverlapError{
			ActiveRunID:        activeRunID,
			ConflictingTargets: sortedKeys(conflictingTargets),
			ConflictingDomains: sortedKeys(conflictingDomains),
		}
	}

	c.active[runID] = &activeLease{
		runID:     runID,
		targetIDs: targetIDs,
		domains:   domains,
	}
	return &Lease{coordinator: c, runID: runID}, nil
}

func (c *Coordinator) release(runID string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	delete(c.active, runID)
}

// ActiveCount returns the number of currently registered runs.
func (c *Coordinator) ActiveCount() int {
	c.mu.Lock()
	defer c.mu.Unlock()
	return len(c.active)
}

func sortedKeys(set map[string]struct{}) []string {
	out := make([]string, 0, len(set))
	for key := range set {
		out = append(out, key)
	}
	sort.Strings(out)
	return out
}
