package cluster

import "testing"

// A slot claim carrying a higher configEpoch unconditionally overwrites
// local mappings and clears residual MIGRATING/IMPORTING state.
func TestHigherEpochClaimClearsResidualState(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })

	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(tag+"1", "v1"))))
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))
	_, err := c.MigrateSlot(slot)
	mustOK(t, err)

	mustOK(t, c.ClaimSlot(b.ID(), slot))
	c.GossipConverge()

	for _, n := range c.Nodes() {
		if st := n.OwnerOf(slot); st.OwnerID != b.ID() {
			t.Fatalf("node %s sees slot %d owner %q, want %q", n.ID(), slot, st.OwnerID, b.ID())
		}
	}
	if _, ok := a.MigratingTarget(slot); ok {
		t.Fatal("residual MIGRATING state on source after higher-epoch claim")
	}
	if _, ok := b.ImportingSource(slot); ok {
		t.Fatal("residual IMPORTING state on target after claim")
	}
}

// Two masters claiming the same slot at the same configEpoch: the
// lexicographically smaller node ID wins and the loser bumps its epoch.
func TestConfigEpochCollisionTieBreak(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	const slot = 100
	const epoch = 10

	forceClaim := func(n *Node) {
		n.mu.Lock()
		n.currentEpoch = epoch
		n.configEpoch = epoch
		n.slots[slot] = SlotState{OwnerID: n.id, OwnerAddr: n.addr, Epoch: epoch}
		n.mu.Unlock()
	}
	forceClaim(a) // "aaaaaaaa"
	forceClaim(b) // "bbbbbbbb"

	c.GossipConverge()

	for _, n := range c.Nodes() {
		if st := n.OwnerOf(slot); st.OwnerID != a.ID() {
			t.Fatalf("node %s sees slot %d owner %q, want smaller ID %q",
				n.ID(), slot, st.OwnerID, a.ID())
		}
	}
	if got := b.ConfigEpoch(); got <= epoch {
		t.Fatalf("loser configEpoch = %d, want > %d (auto-increment)", got, epoch)
	}
	if got := a.ConfigEpoch(); got != epoch {
		t.Fatalf("winner configEpoch = %d, want unchanged %d", got, epoch)
	}
}

// After a failover the promoted node owns the failed master's slots at a
// higher configEpoch, and the whole cluster converges to that view.
func TestFailoverEpochArbitration(t *testing.T) {
	c, a, b, d := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(tag+"1", "v1"))))

	prevEpoch := d.ConfigEpoch()
	taken, err := c.Failover(a.ID(), d.ID())
	mustOK(t, err)
	if taken != 5461 {
		t.Fatalf("failover took %d slots, want 5461", taken)
	}
	if got := d.ConfigEpoch(); got <= prevEpoch {
		t.Fatalf("promoted node configEpoch = %d, want > %d", got, prevEpoch)
	}
	for _, n := range c.Nodes() {
		if st := n.OwnerOf(slot); st.OwnerID != d.ID() {
			t.Fatalf("node %s sees slot %d owner %q, want %q", n.ID(), slot, st.OwnerID, d.ID())
		}
	}
	// Requests for the failed master's slots redirect to the new master.
	r := mustRedirect(t, execErr(c.Execute(b.ID(), nil, Get(tag+"1"))), RouteMoved)
	if r.NodeID != d.ID() {
		t.Fatalf("MOVED should point to %s, got %+v", d.ID(), r)
	}
}

// A partition lets both sides claim the same slot at the same epoch; on
// heal the cluster converges to the smaller node ID and the loser's
// configEpoch is bumped past the contested epoch.
func TestPartitionHealEpochConvergence(t *testing.T) {
	c := NewCluster()
	a := c.AddNode("aaaaaaaa", "127.0.0.1:7001")
	b := c.AddNode("bbbbbbbb", "127.0.0.1:7002")
	d := c.AddNode("cccccccc", "127.0.0.1:7003")
	e := c.AddNode("dddddddd", "127.0.0.1:7004")
	mustOK(t, c.AssignSlots(a.ID(), 0, 8191))
	mustOK(t, c.AssignSlots(e.ID(), 8192, 16383))
	c.GossipConverge()

	tag, slot := findTag(t, func(s uint16) bool { return s <= 8191 })
	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(tag+"1", "v1"))))

	side1 := map[string]bool{a.ID(): true, b.ID(): true}
	side2 := map[string]bool{d.ID(): true, e.ID(): true}

	// Side 1 finishes a migration of the slot from a to b.
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))
	if _, err := c.MigrateSlot(slot); err != nil {
		t.Fatal(err)
	}
	mustOK(t, c.ClaimSlot(b.ID(), slot))
	c.gossipConverge(side1)

	// Side 2, isolated, claims the same slot for d at the same epoch.
	mustOK(t, c.ClaimSlot(d.ID(), slot))
	c.gossipConverge(side2)

	if got := b.OwnerOf(slot).OwnerID; got != b.ID() {
		t.Fatalf("side 1 owner = %q, want %q", got, b.ID())
	}
	if got := d.OwnerOf(slot).OwnerID; got != d.ID() {
		t.Fatalf("side 2 owner = %q, want %q", got, d.ID())
	}
	if e1, e2 := b.OwnerOf(slot).Epoch, d.OwnerOf(slot).Epoch; e1 != e2 {
		t.Fatalf("test setup: contested epochs differ (%d vs %d)", e1, e2)
	}
	contested := b.OwnerOf(slot).Epoch

	// Heal: full-mesh gossip must converge on the smaller node ID.
	c.GossipConverge()
	for _, n := range c.Nodes() {
		if st := n.OwnerOf(slot); st.OwnerID != b.ID() {
			t.Fatalf("node %s sees slot %d owner %q, want %q",
				n.ID(), slot, st.OwnerID, b.ID())
		}
	}
	if got := d.ConfigEpoch(); got <= contested {
		t.Fatalf("loser configEpoch = %d, want > contested epoch %d", got, contested)
	}
	// Routing everywhere points at the winner.
	r := mustRedirect(t, execErr(c.Execute(e.ID(), nil, Get(tag+"1"))), RouteMoved)
	if r.NodeID != b.ID() {
		t.Fatalf("MOVED should point to %s, got %+v", b.ID(), r)
	}
}
