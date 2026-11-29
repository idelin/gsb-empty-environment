package cluster

import "fmt"

// SetMigrating marks a slot on the source node as MIGRATING -> dst.
func (c *Cluster) SetMigrating(slot uint16, srcID, dstID string) error {
	src, dst := c.Node(srcID), c.Node(dstID)
	if src == nil || dst == nil {
		return fmt.Errorf("cluster: unknown node %q or %q", srcID, dstID)
	}
	src.mu.Lock()
	src.migrating[slot] = peer{id: dst.id, addr: dst.addr}
	src.mu.Unlock()
	return nil
}

// SetImporting marks a slot on the target node as IMPORTING <- src.
func (c *Cluster) SetImporting(slot uint16, dstID, srcID string) error {
	dst, src := c.Node(dstID), c.Node(srcID)
	if dst == nil || src == nil {
		return fmt.Errorf("cluster: unknown node %q or %q", dstID, srcID)
	}
	dst.mu.Lock()
	dst.importing[slot] = peer{id: src.id, addr: src.addr}
	dst.mu.Unlock()
	return nil
}

// StartMigration puts the slot into MIGRATING on the source and IMPORTING
// on the target. The source must currently own the slot.
func (c *Cluster) StartMigration(slot uint16, srcID, dstID string) error {
	src := c.Node(srcID)
	if src == nil {
		return fmt.Errorf("cluster: unknown node %q", srcID)
	}
	if st := src.OwnerOf(slot); st.OwnerID != srcID {
		return fmt.Errorf("cluster: node %q does not own slot %d", srcID, slot)
	}
	if err := c.SetMigrating(slot, srcID, dstID); err != nil {
		return err
	}
	return c.SetImporting(slot, dstID, srcID)
}

// migratingNode returns the node whose slot is in MIGRATING state, if any.
func (c *Cluster) migratingNode(slot uint16) *Node {
	for _, n := range c.Nodes() {
		if _, ok := n.MigratingTarget(slot); ok {
			return n
		}
	}
	return nil
}

// MigrateKey atomically moves one key from the migration source to the
// target. The key's stripe lock is held for the whole transfer, so
// concurrent writes to the key block until the move finishes (and then
// observe the post-migration routing, typically an ASK redirect). If the
// target rejects the import, the key is restored on the source (rollback)
// and an error is returned.
func (c *Cluster) MigrateKey(slot uint16, key string) error {
	if KeySlot(key) != slot {
		return fmt.Errorf("cluster: key %q does not belong to slot %d", key, slot)
	}
	src := c.migratingNode(slot)
	if src == nil {
		return fmt.Errorf("cluster: slot %d is not in MIGRATING state", slot)
	}
	targetID, _ := src.MigratingTarget(slot)
	dst := c.Node(targetID)
	if dst == nil {
		return fmt.Errorf("cluster: unknown migration target %q", targetID)
	}
	unlock := src.lockStripes([]string{key})
	defer unlock()

	src.mu.Lock()
	val, ok := src.data[key]
	if !ok {
		src.mu.Unlock()
		return fmt.Errorf("cluster: key %q not found on source %q", key, src.id)
	}
	delete(src.data, key)
	src.mu.Unlock()

	if c.preTransferHook != nil {
		c.preTransferHook(slot, key)
	}

	if err := dst.importKey(slot, src.id, key, val); err != nil {
		src.mu.Lock()
		src.data[key] = val // rollback: restore the key on the source
		src.mu.Unlock()
		return fmt.Errorf("cluster: migrating key %q failed, rolled back: %w", key, err)
	}
	return nil
}

// importKey is the authorized target-side ingest path for a migrated key
// (the internal equivalent of ASKING + RESTORE). It refuses keys for slots
// not importing from the claimed source.
func (n *Node) importKey(slot uint16, srcID, key, val string) error {
	if KeySlot(key) != slot {
		return fmt.Errorf("cluster: key %q does not belong to slot %d", key, slot)
	}
	n.mu.Lock()
	defer n.mu.Unlock()
	p, ok := n.importing[slot]
	if !ok || p.id != srcID {
		return fmt.Errorf("cluster: slot %d on %q is not IMPORTING from %q", slot, n.id, srcID)
	}
	n.data[key] = val
	return nil
}

// MigrateSlot moves every key of the slot still present on the source.
// It returns the number of keys migrated.
func (c *Cluster) MigrateSlot(slot uint16) (int, error) {
	src := c.migratingNode(slot)
	if src == nil {
		return 0, fmt.Errorf("cluster: slot %d is not in MIGRATING state", slot)
	}
	migrated := 0
	for _, key := range src.KeysInSlot(slot) {
		if err := c.MigrateKey(slot, key); err != nil {
			return migrated, err
		}
		migrated++
	}
	return migrated, nil
}

// ClaimSlot makes a node take ownership of a slot with a freshly bumped
// configEpoch (currentEpoch+1), and clears any local MIGRATING/IMPORTING
// state for it. The claim becomes visible to other nodes via gossip.
func (c *Cluster) ClaimSlot(nodeID string, slot uint16) error {
	n := c.Node(nodeID)
	if n == nil {
		return fmt.Errorf("cluster: unknown node %q", nodeID)
	}
	n.mu.Lock()
	n.currentEpoch++
	n.configEpoch = n.currentEpoch
	n.slots[slot] = SlotState{OwnerID: n.id, OwnerAddr: n.addr, Epoch: n.configEpoch}
	delete(n.migrating, slot)
	delete(n.importing, slot)
	n.mu.Unlock()
	return nil
}

// FinishMigration completes a slot migration: the slot must be fully
// drained from the source, then the target claims it with a bumped
// configEpoch and the claim is broadcast until the cluster converges.
func (c *Cluster) FinishMigration(slot uint16, dstID string) error {
	if c.Node(dstID) == nil {
		return fmt.Errorf("cluster: unknown node %q", dstID)
	}
	if src := c.migratingNode(slot); src != nil {
		if keys := src.KeysInSlot(slot); len(keys) > 0 {
			return fmt.Errorf("cluster: slot %d still has %d keys on source %q", slot, len(keys), src.id)
		}
	}
	if err := c.ClaimSlot(dstID, slot); err != nil {
		return err
	}
	c.GossipConverge()
	return nil
}
