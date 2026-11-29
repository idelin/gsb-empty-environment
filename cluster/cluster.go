// Package cluster implements the Redis Cluster control-plane mechanics:
// CRC16/hash-tag slot mapping, online per-key slot migration with the
// MIGRATING/IMPORTING state machine, strict MOVED/ASK/ASKING/TRYAGAIN
// routing, and gossip-based slot table convergence with configEpoch
// arbitration (including equal-epoch tie-breaking by node ID).
//
// The package has no dependencies outside the Go standard library.
package cluster

import (
	"fmt"
	"sort"
	"sync"
)

// Cluster is a set of nodes exchanging slot ownership claims via gossip.
type Cluster struct {
	mu    sync.RWMutex
	nodes map[string]*Node
	order []string // deterministic iteration order

	// preTransferHook, when set, runs inside MigrateKey after the key was
	// deleted on the source and before it is imported on the target, while
	// the key's stripe lock is held. Used by tests to pause migration.
	preTransferHook func(slot uint16, key string)
}

// NewCluster returns an empty cluster.
func NewCluster() *Cluster {
	return &Cluster{nodes: make(map[string]*Node)}
}

// AddNode registers a new master. Fresh nodes receive sequential config
// epochs, mirroring Redis Cluster bus epoch assignment at cluster creation.
func (c *Cluster) AddNode(id, addr string) *Node {
	c.mu.Lock()
	defer c.mu.Unlock()
	n := &Node{
		id:        id,
		addr:      addr,
		migrating: make(map[uint16]peer),
		importing: make(map[uint16]peer),
		data:      make(map[string]string),
	}
	n.configEpoch = uint64(len(c.order))
	n.currentEpoch = n.configEpoch
	c.nodes[id] = n
	c.order = append(c.order, id)
	return n
}

// Node returns a node by ID, or nil.
func (c *Cluster) Node(id string) *Node {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.nodes[id]
}

// Nodes returns all nodes in registration order.
func (c *Cluster) Nodes() []*Node {
	c.mu.RLock()
	defer c.mu.RUnlock()
	out := make([]*Node, 0, len(c.order))
	for _, id := range c.order {
		out = append(out, c.nodes[id])
	}
	return out
}

// AssignSlots records initial ownership of the slot range [first, last]
// for the given node, stamped with the node's current configEpoch.
func (c *Cluster) AssignSlots(nodeID string, first, last uint16) error {
	n := c.Node(nodeID)
	if n == nil {
		return fmt.Errorf("cluster: unknown node %q", nodeID)
	}
	n.mu.Lock()
	defer n.mu.Unlock()
	for s := first; s <= last; s++ {
		n.slots[s] = SlotState{OwnerID: n.id, OwnerAddr: n.addr, Epoch: n.configEpoch}
	}
	return nil
}

// Execute routes and runs a command against the given node. It returns a
// *Redirect (MOVED/ASK/TRYAGAIN) or ErrCrossSlot when the command cannot
// be served locally. A nil session is treated as never ASKING.
func (c *Cluster) Execute(nodeID string, sess *Session, cmd Command) (Reply, error) {
	n := c.Node(nodeID)
	if n == nil {
		return Reply{}, fmt.Errorf("cluster: unknown node %q", nodeID)
	}
	if err := cmd.validate(); err != nil {
		return Reply{}, err
	}
	slot := KeySlot(cmd.Keys[0])
	for _, k := range cmd.Keys[1:] {
		if KeySlot(k) != slot {
			return Reply{}, ErrCrossSlot
		}
	}
	asking := false
	if sess != nil {
		asking = sess.consumeAsking()
	}
	unlock := n.lockStripes(cmd.Keys)
	defer unlock()
	n.mu.Lock()
	defer n.mu.Unlock()
	if r := n.routeLocked(slot, cmd.Keys, asking); r != nil {
		return Reply{}, r
	}
	return n.applyLocked(cmd), nil
}

// routeLocked decides whether a command on slot may run locally. The
// caller must hold n.mu.
//
// Rules, mirroring Redis Cluster:
//   - slot owned and stable: execute locally.
//   - slot MIGRATING: all keys local -> execute; no key local -> ASK
//     (never MOVED, or clients would permanently remap the slot); keys
//     split -> TRYAGAIN.
//   - slot IMPORTING: only a command carrying the one-shot ASKING flag
//     executes locally (new keys may be created); otherwise MOVED back
//     to the migration source, which still owns the slot.
//   - slot owned elsewhere: MOVED to the owner.
func (n *Node) routeLocked(slot uint16, keys []string, asking bool) *Redirect {
	st := n.slots[slot]
	if st.OwnerID == n.id {
		target, migrating := n.migrating[slot]
		if !migrating {
			return nil
		}
		local := 0
		for _, k := range keys {
			if _, ok := n.data[k]; ok {
				local++
			}
		}
		switch {
		case local == len(keys):
			return nil
		case local == 0:
			return &Redirect{Type: RouteAsk, Slot: slot, NodeID: target.id, Addr: target.addr}
		default:
			return &Redirect{Type: RouteTryAgain, Slot: slot, NodeID: target.id, Addr: target.addr}
		}
	}
	if source, importing := n.importing[slot]; importing {
		if asking {
			return nil
		}
		return &Redirect{Type: RouteMoved, Slot: slot, NodeID: source.id, Addr: source.addr}
	}
	return &Redirect{Type: RouteMoved, Slot: slot, NodeID: st.OwnerID, Addr: st.OwnerAddr}
}

// applyLocked executes a command against the local keyspace. The caller
// must hold n.mu.
func (n *Node) applyLocked(cmd Command) Reply {
	switch cmd.Op {
	case OpGet:
		v, ok := n.data[cmd.Keys[0]]
		return Reply{Values: []string{v}, Exists: []bool{ok}}
	case OpSet:
		n.data[cmd.Keys[0]] = cmd.Vals[0]
		return Reply{}
	case OpDel:
		count := 0
		for _, k := range cmd.Keys {
			if _, ok := n.data[k]; ok {
				delete(n.data, k)
				count++
			}
		}
		return Reply{Count: count}
	case OpMGet:
		rep := Reply{Values: make([]string, len(cmd.Keys)), Exists: make([]bool, len(cmd.Keys))}
		for i, k := range cmd.Keys {
			rep.Values[i], rep.Exists[i] = n.data[k]
		}
		return rep
	case OpMSet:
		for i, k := range cmd.Keys {
			n.data[k] = cmd.Vals[i]
		}
		return Reply{}
	}
	return Reply{}
}

// lockStripes locks the striped key locks for the given keys in a
// canonical order and returns the unlock function.
func (n *Node) lockStripes(keys []string) func() {
	seen := make(map[int]bool, len(keys))
	var idx []int
	for _, k := range keys {
		i := int(CRC16([]byte(k)) % keyStripes)
		if !seen[i] {
			seen[i] = true
			idx = append(idx, i)
		}
	}
	sort.Ints(idx)
	for _, i := range idx {
		n.keyMu[i].Lock()
	}
	return func() {
		for j := len(idx) - 1; j >= 0; j-- {
			n.keyMu[idx[j]].Unlock()
		}
	}
}
