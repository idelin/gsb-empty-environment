package rediscluster

import "sort"

// Cluster is an in-process Redis Cluster: it owns the node set, serializes
// control-plane operations and maintains the global monotonic configEpoch
// counter used to arbitrate slot ownership.
type Cluster struct {
	nodes         []*Node
	nodeByID      map[string]*Node
	nodeByAddr    map[string]*Node
	currentEpoch  uint64
	migrationLock chan struct{}
}

// NewCluster creates an empty cluster.
func NewCluster() *Cluster {
	return &Cluster{
		nodeByID:      make(map[string]*Node),
		nodeByAddr:    make(map[string]*Node),
		migrationLock: make(chan struct{}, 1),
	}
}

// AddNode joins a new master identified by id and addr. Adding an already
// known id returns the existing node instead of creating a duplicate.
func (c *Cluster) AddNode(id, addr string) *Node {
	if existing, ok := c.nodeByID[id]; ok {
		return existing
	}
	node := &Node{
		id:        id,
		addr:      addr,
		data:      make(map[string]string),
		slots:     make(map[int]slotClaim),
		migrating: make(map[int]string),
		importing: make(map[int]string),
	}
	c.nodes = append(c.nodes, node)
	c.nodeByID[id] = node
	c.nodeByAddr[addr] = node
	return node
}

// NodeByAddr resolves a node by its redirection address.
func (c *Cluster) NodeByAddr(addr string) (*Node, bool) {
	node, ok := c.nodeByAddr[addr]
	return node, ok
}

// Nodes returns a snapshot of the cluster membership.
func (c *Cluster) Nodes() []*Node {
	out := make([]*Node, len(c.nodes))
	copy(out, c.nodes)
	return out
}

// CurrentEpoch returns the cluster-wide monotonic currentEpoch counter.
func (c *Cluster) CurrentEpoch() uint64 {
	return c.currentEpoch
}

// bumpEpoch allocates and returns a new strictly increasing global epoch.
func (c *Cluster) bumpEpoch() uint64 {
	c.currentEpoch++
	return c.currentEpoch
}

// AssignSlots assigns every slot in slots to owner and propagates the same
// claim to all members, assigning one fresh configEpoch to the whole batch.
// It is the control-plane primitive used during initial cluster setup and by
// the test harness to construct divergent gossip inputs.
func (c *Cluster) AssignSlots(owner *Node, slots []int) (uint64, error) {
	for _, slot := range slots {
		if slot < 0 || slot >= SlotCount {
			return 0, ErrSlotOutOfRange
		}
	}

	epoch := c.bumpEpoch()

	ordered := c.orderedNodes()
	for _, node := range ordered {
		node.mu.Lock()
	}
	for _, node := range ordered {
		for _, slot := range slots {
			node.slots[slot] = slotClaim{ownerAddr: owner.addr, epoch: epoch}
		}
		if node.id == owner.id {
			node.epoch = epoch
		}
	}
	for _, node := range ordered {
		node.mu.Unlock()
	}
	return epoch, nil
}

// orderedNodes returns the membership sorted by node ID, the canonical lock
// order used by every operation that takes more than one node lock.
func (c *Cluster) orderedNodes() []*Node {
	out := make([]*Node, len(c.nodes))
	copy(out, c.nodes)
	sort.Slice(out, func(i, j int) bool { return out[i].id < out[j].id })
	return out
}

// BeginSlotMigration puts src into MIGRATING(slot -> dst) and dst into
// IMPORTING(slot <- src). Slot ownership does not change yet; the slot table
// keeps pointing at src until SetSlotNode commits the cut-over.
func (c *Cluster) BeginSlotMigration(slot int, src, dst *Node) error {
	c.migrationLock <- struct{}{}
	defer func() { <-c.migrationLock }()
	return c.beginSlotMigrationLocked(slot, src, dst)
}

// beginSlotMigrationLocked assumes the caller holds the migration lock.
func (c *Cluster) beginSlotMigrationLocked(slot int, src, dst *Node) error {
	if slot < 0 || slot >= SlotCount {
		return ErrSlotOutOfRange
	}
	if src == dst {
		return ErrSameNode
	}
	if _, ok := c.nodeByID[src.id]; !ok {
		return ErrUnknownNode
	}
	if _, ok := c.nodeByID[dst.id]; !ok {
		return ErrUnknownNode
	}

	first, second := src, dst
	if lessNodeID(dst, src) {
		first, second = dst, src
	}
	first.mu.Lock()
	second.mu.Lock()
	defer second.mu.Unlock()
	defer first.mu.Unlock()

	claim, ok := src.slots[slot]
	if !ok || claim.ownerAddr != src.addr {
		return ErrSlotNotOwnedBySource
	}
	if _, busy := src.migrating[slot]; busy {
		return ErrMigrationActive
	}
	if _, busy := src.importing[slot]; busy {
		return ErrMigrationActive
	}
	if _, busy := dst.migrating[slot]; busy {
		return ErrMigrationActive
	}
	if _, busy := dst.importing[slot]; busy {
		return ErrMigrationActive
	}

	src.migrating[slot] = dst.addr
	dst.importing[slot] = src.addr
	return nil
}

// MigrateKey atomically hands one key over from a MIGRATING source to its
// IMPORTING destination. Both node stores are locked together for the whole
// transfer, so a data-plane command can never observe the key missing on both
// ends: local reads/writes continue on the source until the swap, after which
// the source answers ASK for that key.
func (c *Cluster) MigrateKey(slot int, key string, src, dst *Node) error {
	if slot < 0 || slot >= SlotCount {
		return ErrSlotOutOfRange
	}
	if key == "" {
		return ErrEmptyKey
	}
	if HashSlot(key) != slot {
		return ErrInvalidSlotKey
	}

	first, second := src, dst
	if lessNodeID(dst, src) {
		first, second = dst, src
	}
	first.mu.Lock()
	second.mu.Lock()
	defer second.mu.Unlock()
	defer first.mu.Unlock()

	dstAddr, ok := src.migrating[slot]
	if !ok || dstAddr != dst.addr {
		return ErrMigrationNotActive
	}
	if srcAddr, ok := dst.importing[slot]; !ok || srcAddr != src.addr {
		return ErrMigrationNotActive
	}

	value, ok := src.data[key]
	if !ok {
		return ErrKeyNotFound
	}
	dst.data[key] = value
	delete(src.data, key)
	return nil
}

// MigrateRemainingKeys atomically moves every key still hashing to slot from
// src to dst in a single locked window and returns how many keys moved.
func (c *Cluster) MigrateRemainingKeys(slot int, src, dst *Node) (int, error) {
	first, second := src, dst
	if lessNodeID(dst, src) {
		first, second = dst, src
	}
	first.mu.Lock()
	second.mu.Lock()
	defer second.mu.Unlock()
	defer first.mu.Unlock()

	dstAddr, ok := src.migrating[slot]
	if !ok || dstAddr != dst.addr {
		return 0, ErrMigrationNotActive
	}
	if srcAddr, ok := dst.importing[slot]; !ok || srcAddr != src.addr {
		return 0, ErrMigrationNotActive
	}

	keys := src.localKeysLocked(slot, 0)
	for _, key := range keys {
		dst.data[key] = src.data[key]
		delete(src.data, key)
	}
	return len(keys), nil
}

// SetSlotNode commits the final slot ownership switch (the Redis CLUSTER
// SETSLOT NODE step): it allocates a fresh configEpoch, records the new
// dst-owns-slot claim on both migration endpoints, bumps their configEpochs,
// and clears the MIGRATING/IMPORTING transient state. Other members converge
// to the new mapping through GossipExchange using "highest configEpoch wins".
func (c *Cluster) SetSlotNode(slot int, src, dst *Node) (uint64, error) {
	c.migrationLock <- struct{}{}
	defer func() { <-c.migrationLock }()
	return c.setSlotNodeLocked(slot, src, dst)
}

// setSlotNodeLocked assumes the caller holds the migration lock.
func (c *Cluster) setSlotNodeLocked(slot int, src, dst *Node) (uint64, error) {
	if slot < 0 || slot >= SlotCount {
		return 0, ErrSlotOutOfRange
	}
	if src == dst {
		return 0, ErrSameNode
	}

	first, second := src, dst
	if lessNodeID(dst, src) {
		first, second = dst, src
	}
	first.mu.Lock()
	second.mu.Lock()
	defer second.mu.Unlock()
	defer first.mu.Unlock()

	dstAddr, migrating := src.migrating[slot]
	srcAddr, importing := dst.importing[slot]
	if !migrating || !importing || dstAddr != dst.addr || srcAddr != src.addr {
		return 0, ErrMigrationNotActive
	}

	epoch := c.bumpEpoch()
	claim := slotClaim{ownerAddr: dst.addr, epoch: epoch}
	src.slots[slot] = claim
	dst.slots[slot] = claim
	src.epoch = epoch
	dst.epoch = epoch
	delete(src.migrating, slot)
	delete(dst.importing, slot)
	return epoch, nil
}

// MigrateSlot runs the full online-migration transaction for slot under the
// cluster migration lock: MIGRATING/IMPORTING arming, atomic transfer of all
// remaining local keys, and the final SetSlotNode cut-over. It is the safe
// primitive when migrations of the same slot may be requested concurrently;
// each committed transaction yields one fresh globally monotonic epoch.
func (c *Cluster) MigrateSlot(slot int, src, dst *Node) (moved int, epoch uint64, err error) {
	c.migrationLock <- struct{}{}
	defer func() { <-c.migrationLock }()

	if err = c.beginSlotMigrationLocked(slot, src, dst); err != nil {
		return 0, 0, err
	}
	moved, err = c.MigrateRemainingKeys(slot, src, dst)
	if err != nil {
		return 0, 0, err
	}
	epoch, err = c.setSlotNodeLocked(slot, src, dst)
	if err != nil {
		return 0, 0, err
	}
	return moved, epoch, nil
}

// GossipExchange merges a received node view into this node's local slot
// table. A slot claim replaces the local one only when its configEpoch is
// strictly higher; equal epochs never overwrite, so a fresh epoch bump is the
// unique way to change ownership (mirroring Redis Cluster gossip semantics
// and preventing split-brain dual masters).
func GossipExchange(node *Node, view NodeView) {
	node.mu.Lock()
	defer node.mu.Unlock()
	for slot, incoming := range view.SlotView {
		current, ok := node.slots[slot]
		if !ok || incoming.Epoch > current.epoch {
			node.slots[slot] = slotClaim{ownerAddr: incoming.OwnerAddr, epoch: incoming.Epoch}
		}
	}
	if view.Epoch > node.epoch {
		node.epoch = view.Epoch
	}
}

// GossipTick performs one full-mesh anti-entropy round: every node merges the
// current view of every other node. Because every merge only accepts strictly
// higher epochs, repeated ticks deterministically converge the whole cluster
// onto one slot table without ever oscillating.
func (c *Cluster) GossipTick() {
	snapshot := make([]NodeView, 0, len(c.nodes))
	for _, node := range c.orderedNodes() {
		snapshot = append(snapshot, node.SnapshotView())
	}
	for _, node := range c.orderedNodes() {
		for _, view := range snapshot {
			if view.NodeID != node.id {
				GossipExchange(node, view)
			}
		}
	}
}

// SlotTable returns a merged cluster-wide slot view using highest-epoch-wins.
// The smart client uses it to build its initial slot cache.
func (c *Cluster) SlotTable() map[int]OwnerEpoch {
	merged := make(map[int]OwnerEpoch)
	for _, node := range c.orderedNodes() {
		view := node.SnapshotView()
		for slot, incoming := range view.SlotView {
			current, ok := merged[slot]
			if !ok || incoming.Epoch > current.Epoch {
				merged[slot] = incoming
			}
		}
	}
	return merged
}

// SlotOwner returns the current highest-epoch owner address of slot and
// whether the slot is assigned at all.
func (c *Cluster) SlotOwner(slot int) (string, bool) {
	owner, ok := c.SlotTable()[slot]
	if !ok {
		return "", false
	}
	return owner.OwnerAddr, true
}
