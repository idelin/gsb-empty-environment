package mglock

import "sort"

// HolderInfo describes one granted lock in a Manager snapshot.
type HolderInfo struct {
	TxnTS uint64
	Mode  Mode
}

// WaiterInfo describes one queued request in a Manager snapshot.
type WaiterInfo struct {
	TxnTS   uint64
	Mode    Mode
	Upgrade bool
}

// ResourceSnapshot is the lock state of one resource at a point in time.
type ResourceSnapshot struct {
	Res     Resource
	Holders []HolderInfo
	Waiters []WaiterInfo
}

// Snapshot is a point-in-time, value-only view of the whole manager. It is
// intended for tests and diagnostics and contains no pointers into the
// manager's mutable state.
type Snapshot struct {
	NextTS    uint64
	TxnCount  int
	Resources []ResourceSnapshot
}

// Snapshot takes a consistent point-in-time view under the manager mutex.
func (m *Manager) Snapshot() Snapshot {
	m.mu.Lock()
	defer m.mu.Unlock()

	names := make([]string, 0, len(m.nodes))
	for name := range m.nodes {
		names = append(names, name)
	}
	sort.Strings(names)

	snap := Snapshot{
		NextTS:    m.nextTS,
		TxnCount:  len(m.txns),
		Resources: make([]ResourceSnapshot, 0, len(names)),
	}
	for _, name := range names {
		node := m.nodes[name]
		rs := ResourceSnapshot{Res: node.res}
		for holder, mode := range node.holders {
			rs.Holders = append(rs.Holders, HolderInfo{TxnTS: holder.ts, Mode: mode})
		}
		sort.Slice(rs.Holders, func(i, j int) bool { return rs.Holders[i].TxnTS < rs.Holders[j].TxnTS })
		for _, req := range node.waiters {
			rs.Waiters = append(rs.Waiters, WaiterInfo{
				TxnTS:   req.txn.ts,
				Mode:    req.mode,
				Upgrade: req.upgrade,
			})
		}
		snap.Resources = append(snap.Resources, rs)
	}
	return snap
}

// TxnCount reports how many transactions the manager has created.
func (m *Manager) TxnCount() int {
	m.mu.Lock()
	defer m.mu.Unlock()
	return len(m.txns)
}
