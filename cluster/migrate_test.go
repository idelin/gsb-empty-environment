package cluster

import (
	"testing"
	"time"
)

// A command for a slot owned by another node is redirected with MOVED.
func TestMovedForUnownedSlot(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, _ := findTag(t, func(s uint16) bool { return s >= 5461 && s <= 10922 })
	r := mustRedirect(t, execErr(c.Execute(a.ID(), nil, Get(tag+"1"))), RouteMoved)
	if r.NodeID != b.ID() || r.Addr != b.Addr() {
		t.Fatalf("MOVED should point to owner %s (%s), got %s (%s)", b.ID(), b.Addr(), r.NodeID, r.Addr)
	}
}

// While a slot is MIGRATING, the source serves keys it still holds,
// answers ASK (never MOVED) for keys already gone or never existed, and
// answers TRYAGAIN for multi-key commands split across the two nodes.
func TestMigratingSlotRouting(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	k1, k2, k3 := tag+"1", tag+"2", tag+"3"

	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k1, "v1"))))
	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k2, "v2"))))
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))

	// Keys still local are served locally, reads and writes alike.
	rep := mustExec(t, c, a.ID(), nil, Get(k1))
	if rep.Values[0] != "v1" {
		t.Fatalf("GET %q = %q, want v1", k1, rep.Values[0])
	}
	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k1, "v1b"))))

	// Migrate one key away.
	mustOK(t, c.MigrateKey(slot, k1))

	// The migrated key now triggers ASK towards the target, never MOVED.
	r := mustRedirect(t, execErr(c.Execute(a.ID(), nil, Get(k1))), RouteAsk)
	if r.NodeID != b.ID() || r.Addr != b.Addr() || r.Slot != slot {
		t.Fatalf("ASK should point to %s (%s) slot %d, got %+v", b.ID(), b.Addr(), slot, r)
	}
	// A key that never existed in a migrating slot also triggers ASK.
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, Get(k3))), RouteAsk)
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, Set(k3, "v3"))), RouteAsk)

	// The still-local key keeps being served locally.
	rep = mustExec(t, c, a.ID(), nil, Get(k2))
	if rep.Values[0] != "v2" {
		t.Fatalf("GET %q = %q, want v2", k2, rep.Values[0])
	}

	// Multi-key commands split between source and target -> TRYAGAIN.
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, MGet(k1, k2))), RouteTryAgain)
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, MSet(k1, "x", k2, "y"))), RouteTryAgain)
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, Del(k1, k2))), RouteTryAgain)
	// Multi-key command where no key is local -> ASK.
	mustRedirect(t, execErr(c.Execute(a.ID(), nil, MGet(k1, k3))), RouteAsk)
}

// On the IMPORTING target, plain commands are rejected with MOVED back to
// the source; only the single command right after ASKING runs locally,
// including creating brand-new keys.
func TestImportingSlotRequiresAsking(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	k1, k3, k4 := tag+"1", tag+"3", tag+"4"

	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k1, "v1"))))
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))
	mustOK(t, c.MigrateKey(slot, k1))

	// Without ASKING the target rejects with MOVED to the source.
	r := mustRedirect(t, execErr(c.Execute(b.ID(), nil, Get(k1))), RouteMoved)
	if r.NodeID != a.ID() || r.Addr != a.Addr() {
		t.Fatalf("MOVED should point back to source %s (%s), got %+v", a.ID(), a.Addr(), r)
	}

	// ASKING authorizes exactly one command.
	sess := &Session{}
	sess.Asking()
	rep := mustExec(t, c, b.ID(), sess, Get(k1))
	if rep.Values[0] != "v1" {
		t.Fatalf("GET %q on target = %q, want v1", k1, rep.Values[0])
	}
	// The flag was consumed: the very next command is rejected again.
	mustRedirect(t, execErr(c.Execute(b.ID(), sess, Get(k1))), RouteMoved)

	// ASKING also permits creating a key that never existed.
	sess.Asking()
	mustOK(t, execErr(c.Execute(b.ID(), sess, Set(k3, "v3"))))
	// ... but only for that one command.
	mustRedirect(t, execErr(c.Execute(b.ID(), nil, Set(k4, "v4"))), RouteMoved)

	// The created key is really stored on the target.
	sess.Asking()
	rep = mustExec(t, c, b.ID(), sess, Get(k3))
	if rep.Values[0] != "v3" {
		t.Fatalf("GET %q on target = %q, want v3", k3, rep.Values[0])
	}
}

// After the slot is drained and claimed by the target, every node agrees
// on the new owner and residual MIGRATING/IMPORTING state is gone.
func TestFinishMigrationConverges(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	k1, k2, k3 := tag+"1", tag+"2", tag+"3"

	mustOK(t, execErr(c.Execute(a.ID(), nil, MSet(k1, "v1", k2, "v2"))))
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))

	// Cannot finish while keys remain on the source.
	if err := c.FinishMigration(slot, b.ID()); err == nil {
		t.Fatal("FinishMigration must fail while the source still holds keys")
	}

	n, err := c.MigrateSlot(slot)
	mustOK(t, err)
	if n != 2 {
		t.Fatalf("MigrateSlot migrated %d keys, want 2", n)
	}
	mustOK(t, c.FinishMigration(slot, b.ID()))

	for _, n := range c.Nodes() {
		if st := n.OwnerOf(slot); st.OwnerID != b.ID() {
			t.Fatalf("node %s sees slot %d owner %q, want %q", n.ID(), slot, st.OwnerID, b.ID())
		}
	}
	if _, ok := a.MigratingTarget(slot); ok {
		t.Fatal("source still has MIGRATING state after finish")
	}
	if _, ok := b.ImportingSource(slot); ok {
		t.Fatal("target still has IMPORTING state after finish")
	}

	// The old owner now redirects with MOVED; the new owner serves locally
	// without any ASKING.
	r := mustRedirect(t, execErr(c.Execute(a.ID(), nil, Get(k1))), RouteMoved)
	if r.NodeID != b.ID() {
		t.Fatalf("MOVED should point to %s, got %+v", b.ID(), r)
	}
	rep := mustExec(t, c, b.ID(), nil, Get(k1))
	if rep.Values[0] != "v1" {
		t.Fatalf("GET %q = %q, want v1", k1, rep.Values[0])
	}
	mustOK(t, execErr(c.Execute(b.ID(), nil, Set(k3, "v3"))))
}

// If the target rejects the import (here: IMPORTING was never set), the
// key is rolled back on the source and nothing is lost.
func TestMigrateKeyRollback(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	k1 := tag + "1"

	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k1, "v1"))))
	// Only the source side of the migration is configured.
	mustOK(t, c.SetMigrating(slot, a.ID(), b.ID()))

	if err := c.MigrateKey(slot, k1); err == nil {
		t.Fatal("MigrateKey should fail when the target is not IMPORTING")
	}
	rep := mustExec(t, c, a.ID(), nil, Get(k1))
	if rep.Values[0] != "v1" {
		t.Fatalf("after rollback GET %q = %q, want v1", k1, rep.Values[0])
	}
	if keys := b.KeysInSlot(slot); len(keys) != 0 {
		t.Fatalf("target must not hold rolled-back key, has %v", keys)
	}
}

// A write to a key that is mid-migration blocks until the transfer
// completes, then observes the new routing (ASK) instead of corrupting
// the in-flight value.
func TestWriteBlockedDuringKeyMigration(t *testing.T) {
	c, a, b, _ := newCluster3(t)
	tag, slot := findTag(t, func(s uint16) bool { return s <= 5460 })
	k1 := tag + "1"

	mustOK(t, execErr(c.Execute(a.ID(), nil, Set(k1, "v1"))))
	mustOK(t, c.StartMigration(slot, a.ID(), b.ID()))

	started := make(chan struct{})
	release := make(chan struct{})
	c.preTransferHook = func(uint16, string) { close(started); <-release }

	migDone := make(chan error, 1)
	go func() { migDone <- c.MigrateKey(slot, k1) }()
	<-started

	setDone := make(chan error, 1)
	go func() {
		_, err := c.Execute(a.ID(), nil, Set(k1, "v2"))
		setDone <- err
	}()
	select {
	case <-setDone:
		t.Fatal("SET on a migrating key must block until the transfer ends")
	case <-time.After(100 * time.Millisecond):
	}
	close(release)

	mustOK(t, <-migDone)
	// The blocked write now sees the key is gone and is redirected.
	mustRedirect(t, <-setDone, RouteAsk)

	// The target holds the pre-write value; the blocked write did not
	// overwrite the migrated key mid-flight.
	sess := &Session{}
	sess.Asking()
	rep := mustExec(t, c, b.ID(), sess, Get(k1))
	if rep.Values[0] != "v1" {
		t.Fatalf("migrated value = %q, want v1", rep.Values[0])
	}
	c.preTransferHook = nil
}

// Cross-slot multi-key commands are rejected before any routing.
func TestCrossSlotRejected(t *testing.T) {
	c, a, _, _ := newCluster3(t)
	if _, err := c.Execute(a.ID(), nil, MGet("foo", "bar")); err != ErrCrossSlot {
		t.Fatalf("expected ErrCrossSlot, got %v", err)
	}
}

func execErr(_ Reply, err error) error { return err }
