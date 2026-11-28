package rediscluster

import (
	"fmt"
	"sort"
	"sync"
)

// migration tracks one in-progress slot migration.
type migration struct {
	slot  int
	src   string
	dst   string
	epoch uint64
}

// Cluster is an in-process Redis Cluster made of Nodes. It enforces the
// configEpoch arbitration, orchestrates migrations and converges slot
// ownership across all members.
type Cluster struct {
	mu sync.RWMutex

	nodes   map[string]*Node
	current uint64

	// slotEpoch is the highest configEpoch ever accepted per slot and is the
	// arbitration source for gossip-style slot assignments.
	slotEpoch [HashSlots]uint64
	// slotOwner caches the current owner address per slot.
	slotOwner [HashSlots]string

	migrations map[int]*migration
}

// NewCluster creates an empty cluster.
func NewCluster() *Cluster {
	return &Cluster{
		nodes:      make(map[string]*Node),
		migrations: make(map[int]*migration),
	}
}

// AddNode registers a node with the cluster.
func (c *Cluster) AddNode(node *Node) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if node == nil {
		return ErrUnknownNode
	}
	if _, exists := c.nodes[node.addr]; exists {
		return fmt.Errorf("rediscluster: node %q already registered", node.addr)
	}
	c.nodes[node.addr] = node
	for slot := 0; slot < HashSlots; slot++ {
		if owner := c.slotOwner[slot]; owner != "" {
			node.SetSlotRemote(slot, owner, c.slotEpoch[slot])
		}
	}
	return nil
}

// Node returns the node registered at addr, or nil when unknown.
func (c *Cluster) Node(addr string) *Node {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.nodes[addr]
}

// Addrs returns the sorted registered node addresses.
func (c *Cluster) Addrs() []string {
	c.mu.RLock()
	defer c.mu.RUnlock()
	addrs := make([]string, 0, len(c.nodes))
	for addr := range c.nodes {
		addrs = append(addrs, addr)
	}
	sort.Strings(addrs)
	return addrs
}

// CurrentEpoch returns the cluster current epoch counter.
func (c *Cluster) CurrentEpoch() uint64 {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.current
}

// SlotOwner returns the current owner address of slot.
func (c *Cluster) SlotOwner(slot int) string {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.slotOwner[slot]
}

// SlotEpoch returns the highest accepted configEpoch for slot.
func (c *Cluster) SlotEpoch(slot int) uint64 {
	c.mu.RLock()
	defer c.mu.RUnlock()
	return c.slotEpoch[slot]
}

// AssignSlots distributes all hash slots evenly across the registered nodes
// in address order at configEpoch 1. It is used to bootstrap the cluster.
func (c *Cluster) AssignSlots() error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if len(c.nodes) == 0 {
		return ErrNoNode
	}
	addrs := make([]string, 0, len(c.nodes))
	for addr := range c.nodes {
		addrs = append(addrs, addr)
	}
	sort.Strings(addrs)

	for slot := 0; slot < HashSlots; slot++ {
		owner := addrs[slot%len(addrs)]
		c.assignLocked(slot, owner, 1)
	}
	c.current = 1
	return nil
}

// ApplySlotAssignment processes a gossip-style slot assignment.
//
// A strictly greater configEpoch always wins and is atomically broadcast to
// every node. Equal or lower epochs cannot change ownership and are rejected
// with ErrStaleEpoch, matching the Redis Cluster convergence rule that slot
// ownership only moves forward. Equal-epoch races (the result of two
// independent failovers) are resolved deterministically by
// ResolveEpochConflict after the conflict is bumped to a new epoch.
func (c *Cluster) ApplySlotAssignment(slot int, addr string, epoch uint64) error {
	c.mu.Lock()
	defer c.mu.Unlock()
	if _, ok := c.nodes[addr]; !ok {
		return ErrUnknownNode
	}

	if epoch <= c.slotEpoch[slot] {
		return ErrStaleEpoch
	}
	c.assignLocked(slot, addr, epoch)
	if epoch > c.current {
		c.current = epoch
	}
	return nil
}

// ResolveEpochConflict converges a slot when two nodes hold the same
// configEpoch for it. A fresh epoch strictly greater than the conflict epoch
// is allocated, ownership is awarded deterministically to the node with the
// lexicographically larger cluster node id (independent of message
// delivery order) and the decision is atomically broadcast.
func (c *Cluster) ResolveEpochConflict(slot int, candidateA, candidateB string) (winner string, epoch uint64, err error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	nodeA, ok := c.nodes[candidateA]
	if !ok {
		return "", 0, ErrUnknownNode
	}
	nodeB, ok := c.nodes[candidateB]
	if !ok {
		return "", 0, ErrUnknownNode
	}

	winner = candidateA
	if nodeB.id > nodeA.id {
		winner = candidateB
	}
	epoch = c.current + 1
	c.current = epoch
	c.assignLocked(slot, winner, epoch)
	return winner, epoch, nil
}

// assignLocked atomically broadcasts slot ownership to every node. Callers
// must hold c.mu.
func (c *Cluster) assignLocked(slot int, owner string, epoch uint64) {
	for addr, node := range c.nodes {
		if addr == owner {
			node.SetSlotNode(slot, epoch)
		} else {
			node.SetSlotRemote(slot, owner, epoch)
		}
	}
	c.slotOwner[slot] = owner
	c.slotEpoch[slot] = epoch
}

// BeginMigration marks slot as MIGRATING on src and IMPORTING on dst and
// allocates a new cluster-wide configEpoch that will carry the final
// ownership switch.
func (c *Cluster) BeginMigration(slot int, src, dst string) (uint64, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	source, ok := c.nodes[src]
	if !ok {
		return 0, ErrUnknownNode
	}
	target, ok := c.nodes[dst]
	if !ok {
		return 0, ErrUnknownNode
	}
	if src == dst {
		return 0, fmt.Errorf("rediscluster: source and destination must differ")
	}
	if c.slotOwner[slot] != src {
		return 0, fmt.Errorf("rediscluster: %q does not own slot %d", src, slot)
	}
	if _, busy := c.migrations[slot]; busy {
		return 0, ErrSlotBusy
	}
	if source.SlotState(slot) != Owned {
		return 0, ErrSlotBusy
	}

	epoch := c.current + 1
	c.current = epoch

	if err := source.SetSlotMigrating(slot, dst); err != nil {
		return 0, err
	}
	if err := target.SetSlotImporting(slot, src); err != nil {
		source.SetSlotStable(slot)
		return 0, err
	}

	c.migrations[slot] = &migration{slot: slot, src: src, dst: dst, epoch: epoch}
	return epoch, nil
}

// MigrateKey atomically moves key from the migration source to the
// destination (MIGRATE). Both node stores are updated under the node locks,
// so a concurrent client never observes the key on both nodes or on neither.
func (c *Cluster) MigrateKey(slot int, key string) error {
	c.mu.RLock()
	m, ok := c.migrations[slot]
	if !ok {
		c.mu.RUnlock()
		return ErrNotMigrating
	}

	source := c.nodes[m.src]
	target := c.nodes[m.dst]
	c.mu.RUnlock()

	// Acquire node locks in a stable address order to avoid lock cycles,
	// while the migration metadata is snapshotted under the cluster lock.
	first, second := orderedNodes(source, target)
	first.mu.Lock()
	defer first.mu.Unlock()
	second.mu.Lock()
	defer second.mu.Unlock()

	value, ok := source.keys[key]
	if !ok {
		return ErrNoSuchKey
	}
	if Slot(key) != slot {
		return fmt.Errorf("rediscluster: key %q does not belong to slot %d", key, slot)
	}
	target.keys[key] = value
	delete(source.keys, key)
	return nil
}

func orderedNodes(a, b *Node) (*Node, *Node) {
	if a.addr < b.addr {
		return a, b
	}
	return b, a
}

// CompleteMigration drains any key still local to the source, atomically
// switches slot ownership to the destination with the migration configEpoch
// and clears the transient routing states (SETSLOT NODE convergence).
func (c *Cluster) CompleteMigration(slot int) error {
	c.mu.Lock()
	m, ok := c.migrations[slot]
	if !ok {
		c.mu.Unlock()
		return ErrNotMigrating
	}
	delete(c.migrations, slot)

	source := c.nodes[m.src]
	target := c.nodes[m.dst]

	// Drain remaining keys so the ownership switch never loses data.
	source.mu.Lock()
	target.mu.Lock()
	for key, value := range source.keys {
		if Slot(key) == slot {
			target.keys[key] = value
			delete(source.keys, key)
		}
	}
	target.mu.Unlock()
	source.mu.Unlock()

	if m.epoch <= c.slotEpoch[slot] {
		c.mu.Unlock()
		return ErrStaleEpoch
	}
	c.assignLocked(slot, m.dst, m.epoch)
	c.mu.Unlock()
	return nil
}

// CancelMigration aborts a half-finished migration and rolls it back
// (SETSLOT STABLE): every key already moved to the destination is restored to
// the source, the MIGRATING/IMPORTING markers are cleared and ownership
// stays with the source. No key is lost.
func (c *Cluster) CancelMigration(slot int) error {
	c.mu.Lock()
	m, ok := c.migrations[slot]
	if !ok {
		c.mu.Unlock()
		return ErrNotMigrating
	}
	delete(c.migrations, slot)

	source := c.nodes[m.src]
	target := c.nodes[m.dst]

	source.mu.Lock()
	target.mu.Lock()
	for key, value := range target.keys {
		if Slot(key) == slot {
			source.keys[key] = value
			delete(target.keys, key)
		}
	}
	target.mu.Unlock()
	source.mu.Unlock()

	source.SetSlotStable(slot)
	target.resetImporting(slot)
	c.mu.Unlock()
	return nil
}

// Failover promotes a node and reassigns every slot owned by oldMaster to
// newMaster under a fresh, strictly greater configEpoch. It refuses to run
// while the master still has MIGRATING slots so that a migration and a
// failover cannot interleave into a split-brain ownership.
func (c *Cluster) Failover(oldMaster, newMaster string) (uint64, error) {
	c.mu.Lock()
	defer c.mu.Unlock()

	if _, ok := c.nodes[newMaster]; !ok {
		return 0, ErrUnknownNode
	}
	if _, ok := c.nodes[oldMaster]; !ok {
		return 0, ErrUnknownNode
	}
	if oldMaster == newMaster {
		return 0, fmt.Errorf("rediscluster: old and new master must differ")
	}

	for slot := 0; slot < HashSlots; slot++ {
		if c.slotOwner[slot] == oldMaster {
			if c.nodes[oldMaster].SlotState(slot) == Migrating {
				return 0, ErrMigrationInProgress
			}
		}
	}

	epoch := c.current + 1
	c.current = epoch
	for slot := 0; slot < HashSlots; slot++ {
		if c.slotOwner[slot] == oldMaster {
			c.assignLocked(slot, newMaster, epoch)
		}
	}
	return epoch, nil
}
