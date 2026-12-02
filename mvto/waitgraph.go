package mvto

// wouldCycleLocked reports whether adding waiter -> blocker would close a
// cycle. waitFor edges point from a waiting transaction to the writer it
// depends on, so the graph already contains blocker -> ... -> waiter exactly
// when the new edge creates a cycle.
func (db *DB) wouldCycleLocked(waiter, blocker *Transaction) bool {
	if waiter == blocker {
		return true
	}
	stack := []*Transaction{blocker}
	seen := map[*Transaction]struct{}{blocker: {}}
	for len(stack) > 0 {
		last := len(stack) - 1
		node := stack[last]
		stack = stack[:last]
		if node == waiter {
			return true
		}
		next := db.waitFor[node]
		if next == nil {
			continue
		}
		if _, ok := seen[next]; ok {
			continue
		}
		seen[next] = struct{}{}
		stack = append(stack, next)
	}
	return false
}

// leaveWaitGraphLocked removes edges incident to t. After commit, waiters must
// retry and observe committed versions; after abort, versions are gone, so the
// stale graph edges are meaningless.
func (db *DB) leaveWaitGraphLocked(t *Transaction) {
	delete(db.waitFor, t)
	for waiter, blocker := range db.waitFor {
		if blocker == t {
			delete(db.waitFor, waiter)
		}
	}
}

// HasWaitCycle reports whether the current wait-for graph contains a cycle.
// With monotonically increasing begin timestamps, read edges strictly decrease
// in timestamp order, so normal operation is acyclic; this method exists for
// defensive auditing.
func (db *DB) HasWaitCycle() bool {
	db.mu.Lock()
	defer db.mu.Unlock()
	return db.hasWaitCycleLocked()
}

func (db *DB) hasWaitCycleLocked() bool {
	for waiter, blocker := range db.waitFor {
		if db.wouldCycleLocked(waiter, blocker) {
			return true
		}
	}
	return false
}
