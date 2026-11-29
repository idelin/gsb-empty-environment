package cluster

import "sync"

// keyStripes is the number of striped locks guarding per-key writes and
// key migration, so a key being migrated is serialized against writes to
// the same key without blocking unrelated keys.
const keyStripes = 64

// peer identifies another cluster node.
type peer struct {
	id   string
	addr string
}

// SlotState is the cluster-wide agreed ownership of a single hash slot.
type SlotState struct {
	OwnerID   string
	OwnerAddr string
	Epoch     uint64 // configEpoch of the owner when it claimed the slot
}

// Node is a single Redis Cluster master: it owns a slot table, tracks
// MIGRATING/IMPORTING slot states, and holds the keyspace for its slots.
type Node struct {
	mu           sync.RWMutex
	id           string
	addr         string
	slots        [NumSlots]SlotState
	migrating    map[uint16]peer // slot -> target node (I am the source)
	importing    map[uint16]peer // slot -> source node (I am the target)
	data         map[string]string
	configEpoch  uint64 // this node's own config epoch (masters only)
	currentEpoch uint64 // highest config epoch this node has ever seen
	keyMu        [keyStripes]sync.Mutex
}

// ID returns the cluster node ID.
func (n *Node) ID() string { return n.id }

// Addr returns the node address advertised in MOVED/ASK redirects.
func (n *Node) Addr() string { return n.addr }

// ConfigEpoch returns the node's own config epoch.
func (n *Node) ConfigEpoch() uint64 {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.configEpoch
}

// CurrentEpoch returns the highest config epoch the node has observed.
func (n *Node) CurrentEpoch() uint64 {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.currentEpoch
}

// OwnerOf returns the slot ownership record as currently known by the node.
func (n *Node) OwnerOf(slot uint16) SlotState {
	n.mu.RLock()
	defer n.mu.RUnlock()
	return n.slots[slot]
}

// MigratingTarget reports whether the slot is in MIGRATING state and, if
// so, the migration target node ID.
func (n *Node) MigratingTarget(slot uint16) (string, bool) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	p, ok := n.migrating[slot]
	return p.id, ok
}

// ImportingSource reports whether the slot is in IMPORTING state and, if
// so, the migration source node ID.
func (n *Node) ImportingSource(slot uint16) (string, bool) {
	n.mu.RLock()
	defer n.mu.RUnlock()
	p, ok := n.importing[slot]
	return p.id, ok
}

// KeysInSlot returns a snapshot of the keys stored locally in a slot.
func (n *Node) KeysInSlot(slot uint16) []string {
	n.mu.RLock()
	defer n.mu.RUnlock()
	var keys []string
	for k := range n.data {
		if KeySlot(k) == slot {
			keys = append(keys, k)
		}
	}
	return keys
}

// stripe returns the striped lock serializing writes and migration of key.
func (n *Node) stripe(key string) *sync.Mutex {
	return &n.keyMu[CRC16([]byte(key))%keyStripes]
}
