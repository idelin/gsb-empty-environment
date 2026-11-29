package cluster

import "fmt"

// slotClaim is a gossip-advertised slot ownership statement: the sender
// claims the slot at the given configEpoch.
type slotClaim struct {
	slot      uint16
	ownerID   string
	ownerAddr string
	epoch     uint64
}

// Gossip runs one full-mesh gossip round across all nodes.
func (c *Cluster) Gossip() { c.gossipRound(nil) }

// GossipConverge repeats full-mesh gossip rounds until no node changes
// its slot table or epochs any more.
func (c *Cluster) GossipConverge() { c.gossipConverge(nil) }

// gossipConverge is GossipConverge restricted to a member subset (nil =
// all nodes); the subset restriction simulates network partitions.
func (c *Cluster) gossipConverge(members map[string]bool) {
	for i := 0; i < 64; i++ {
		if !c.gossipRound(members) {
			return
		}
	}
}

// gossipRound exchanges claims between every ordered pair of member nodes
// and reports whether any receiver changed state.
func (c *Cluster) gossipRound(members map[string]bool) bool {
	nodes := c.Nodes()
	changed := false
	for _, from := range nodes {
		if members != nil && !members[from.id] {
			continue
		}
		for _, to := range nodes {
			if from == to || (members != nil && !members[to.id]) {
				continue
			}
			if gossipPair(from, to) {
				changed = true
			}
		}
	}
	return changed
}

// gossipPair sends from's slot claims and currentEpoch to to.
func gossipPair(from, to *Node) bool {
	from.mu.RLock()
	msgEpoch := from.currentEpoch
	var claims []slotClaim
	for slot := 0; slot < NumSlots; slot++ {
		if st := from.slots[slot]; st.OwnerID == from.id {
			claims = append(claims, slotClaim{
				slot:      uint16(slot),
				ownerID:   from.id,
				ownerAddr: from.addr,
				epoch:     from.configEpoch,
			})
		}
	}
	from.mu.RUnlock()

	to.mu.Lock()
	defer to.mu.Unlock()
	changed := false
	if msgEpoch > to.currentEpoch {
		to.currentEpoch = msgEpoch
		changed = true
	}
	for _, cl := range claims {
		if to.mergeClaimLocked(cl) {
			changed = true
		}
	}
	return changed
}

// mergeClaimLocked arbitrates one received slot claim against local state.
// The caller must hold n.mu.
//
// Arbitration rules:
//   - a claim with a strictly higher configEpoch unconditionally wins:
//     the local mapping is overwritten and any residual MIGRATING /
//     IMPORTING state for the slot is cleared;
//   - a conflicting claim (different owner) at the SAME epoch is a
//     collision, broken in favor of the lexicographically smaller node
//     ID; if the local node is the loser, it bumps its configEpoch to
//     currentEpoch+1 so its next claim wins cleanly;
//   - lower-epoch or identical claims are ignored.
func (n *Node) mergeClaimLocked(cl slotClaim) bool {
	if cl.epoch > n.currentEpoch {
		n.currentEpoch = cl.epoch
	}
	local := n.slots[cl.slot]
	if local.OwnerID == "" || cl.epoch > local.Epoch {
		n.adoptClaimLocked(cl)
		return true
	}
	if cl.epoch == local.Epoch && cl.ownerID != local.OwnerID && cl.ownerID < local.OwnerID {
		lost := local.OwnerID == n.id
		n.adoptClaimLocked(cl)
		if lost {
			n.currentEpoch++
			n.configEpoch = n.currentEpoch
		}
		return true
	}
	return false
}

// adoptClaimLocked installs a claim and clears residual migration state.
func (n *Node) adoptClaimLocked(cl slotClaim) {
	n.slots[cl.slot] = SlotState{OwnerID: cl.ownerID, OwnerAddr: cl.ownerAddr, Epoch: cl.epoch}
	delete(n.migrating, cl.slot)
	delete(n.importing, cl.slot)
}

// Failover promotes newID to take over every slot of failedID. The new
// master claims the slots with a bumped configEpoch and the claims are
// gossiped until convergence; nodes (including the old master, should it
// return) adopt them because of the strictly higher epoch. It returns the
// number of slots taken over.
func (c *Cluster) Failover(failedID, newID string) (int, error) {
	failed, nw := c.Node(failedID), c.Node(newID)
	if failed == nil || nw == nil {
		return 0, fmt.Errorf("cluster: unknown node %q or %q", failedID, newID)
	}
	nw.mu.Lock()
	nw.currentEpoch++
	nw.configEpoch = nw.currentEpoch
	taken := 0
	for slot := 0; slot < NumSlots; slot++ {
		if nw.slots[slot].OwnerID == failedID {
			nw.slots[slot] = SlotState{OwnerID: nw.id, OwnerAddr: nw.addr, Epoch: nw.configEpoch}
			taken++
		}
	}
	nw.mu.Unlock()
	c.GossipConverge()
	return taken, nil
}
