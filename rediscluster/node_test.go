package rediscluster

import (
	"errors"
	"testing"
)

func newTestCluster(t *testing.T, addrs ...string) *Cluster {
	t.Helper()
	cluster := NewCluster()
	for _, addr := range addrs {
		if err := cluster.AddNode(NewNode(addr)); err != nil {
			t.Fatalf("AddNode(%q): %v", addr, err)
		}
	}
	if err := cluster.AssignSlots(); err != nil {
		t.Fatalf("AssignSlots: %v", err)
	}
	return cluster
}

func strPtr(v string) *string { return &v }

func TestOwnedSlotCommands(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000", "127.0.0.1:7001")
	ownerAddr := cluster.SlotOwner(Slot("alpha"))
	owner := cluster.Node(ownerAddr)
	session := owner.Session()

	if err := session.Set("alpha", "one"); err != nil {
		t.Fatalf("Set: %v", err)
	}
	value, err := session.Get("alpha")
	if err != nil || value != "one" {
		t.Fatalf("Get = (%q,%v), want one,nil", value, err)
	}

	if _, err := session.Get("missing"); !errors.Is(err, ErrNil) {
		t.Fatalf("missing Get error = %v, want ErrNil", err)
	}
}

func TestRemoteSlotReturnsMOVED(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000", "127.0.0.1:7001")
	key := "remote-key"
	ownerAddr := cluster.SlotOwner(Slot(key))

	var other *Node
	for _, addr := range cluster.Addrs() {
		if addr != ownerAddr {
			other = cluster.Node(addr)
		}
	}

	var moved *MovedError
	if _, err := other.Session().Get(key); !errors.As(err, &moved) {
		t.Fatalf("REMOTE Get error = %v, want *MovedError", err)
	}
	if moved.TargetSlot != Slot(key) || moved.TargetNode != ownerAddr {
		t.Fatalf("MOVED = %v, want slot %d -> %s", moved, Slot(key), ownerAddr)
	}
}

func TestMigratingSingleKeyRouting(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000", "127.0.0.1:7001")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]
	key := "{mig}still-local"
	slot := Slot(key)
	// Force src to own the slot.
	if cluster.SlotOwner(slot) != src {
		if err := cluster.ApplySlotAssignment(slot, src, cluster.SlotEpoch(slot)+1); err != nil {
			t.Fatal(err)
		}
	}

	source := cluster.Node(src)
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}

	session := source.Session()

	// Key still local: served directly, even while MIGRATING.
	source.localPut(key, "seed")
	if err := session.Set(key, "v1"); err != nil {
		t.Fatalf("MIGRATING local Set: %v", err)
	}
	if value, err := session.Get(key); err != nil || value != "v1" {
		t.Fatalf("MIGRATING local Get = (%q,%v)", value, err)
	}

	// Key already moved away: ASK, never MOVED.
	var ask *AskError
	_, err := session.Get("{mig}gone")
	if !errors.As(err, &ask) {
		t.Fatalf("MIGRATING missing Get = %v, want *AskError", err)
	}
	if ask.TargetSlot != slot || ask.TargetNode != dst {
		t.Fatalf("ASK = %v, want slot %d -> %s", ask, slot, dst)
	}
	var moved *MovedError
	if errors.As(err, &moved) {
		t.Fatalf("MIGRATING source must not return MOVED, got %v", moved)
	}
}

func TestImportingRequiresASKING(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000", "127.0.0.1:7001")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]
	key := "{imp}k"
	slot := Slot(key)
	if cluster.SlotOwner(slot) != src {
		if err := cluster.ApplySlotAssignment(slot, src, cluster.SlotEpoch(slot)+1); err != nil {
			t.Fatal(err)
		}
	}
	target := cluster.Node(dst)
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}

	// Without ASKING the importing node must bounce with MOVED to the source.
	var moved *MovedError
	if err := target.Session().Set(key, "x"); !errors.As(err, &moved) {
		t.Fatalf("IMPORTING Set without ASKING = %v, want *MovedError", err)
	}
	if moved.TargetNode != src || moved.TargetSlot != slot {
		t.Fatalf("protective MOVED = %v, want slot %d -> %s", moved, slot, src)
	}

	// ASKING allows exactly one command, then clears itself.
	privileged := target.Session()
	if err := privileged.Asking(); err != nil {
		t.Fatal(err)
	}
	if err := privileged.Set(key, "allowed"); err != nil {
		t.Fatalf("Set after ASKING: %v", err)
	}
	if err := privileged.Set(key, "blocked"); !errors.As(err, &moved) {
		t.Fatalf("second Set after one-shot ASKING = %v, want MOVED", err)
	}

	// The one-shot flag is consumed even on a failed (nil) read.
	privileged.Asking()
	if _, err := privileged.Get(key); err != nil {
		t.Fatalf("Get after ASKING: %v", err)
	}
	if _, err := privileged.Get(key); !errors.As(err, &moved) {
		t.Fatalf("flag not cleared after consumed ASKING: %v", err)
	}

	value, _ := target.localGet(key)
	if value != "allowed" {
		t.Fatalf("imported value = %q, want allowed", value)
	}
}

func TestMultiKeyCrossSlot(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000")
	node := cluster.Node(cluster.Addrs()[0])
	session := node.Session()

	if _, err := session.MGet("alpha", "beta"); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("MGet CROSSSLOT = %v", err)
	}
	if err := session.MSet(map[string]string{"alpha": "1", "beta": "2"}); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("MSet CROSSSLOT = %v", err)
	}
}

func TestMigratingMultiKeyVerdicts(t *testing.T) {
	cluster := newTestCluster(t, "127.0.0.1:7000", "127.0.0.1:7001")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]
	keys := []string{"{mk}a", "{mk}b", "{mk}c"}
	slot := Slot(keys[0])
	if cluster.SlotOwner(slot) != src {
		if err := cluster.ApplySlotAssignment(slot, src, cluster.SlotEpoch(slot)+1); err != nil {
			t.Fatal(err)
		}
	}

	source := cluster.Node(src)
	target := cluster.Node(dst)
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}

	session := source.Session()

	// All local -> atomic execution.
	for _, key := range keys {
		source.localPut(key, "v")
	}
	values, err := session.MGet(keys...)
	if err != nil {
		t.Fatalf("all-local MGet: %v", err)
	}
	for i, value := range values {
		if value == nil || *value != "v" {
			t.Fatalf("values[%d] = %v, want v", i, value)
		}
	}

	// Move one key away: partial split -> TRYAGAIN.
	if err := cluster.MigrateKey(slot, keys[1]); err != nil {
		t.Fatal(err)
	}
	if _, err := session.MGet(keys...); !errors.Is(err, ErrTryAgain) {
		t.Fatalf("partial MGet = %v, want TRYAGAIN", err)
	}
	if err := session.MSet(map[string]string{keys[0]: "1", keys[1]: "2"}); !errors.Is(err, ErrTryAgain) {
		t.Fatalf("partial MSet = %v, want TRYAGAIN", err)
	}

	// Move the rest away: all gone -> ASK.
	for _, key := range []string{keys[0], keys[2]} {
		if err := cluster.MigrateKey(slot, key); err != nil {
			t.Fatal(err)
		}
	}
	var ask *AskError
	if _, err := session.MGet(keys...); !errors.As(err, &ask) {
		t.Fatalf("all-gone MGet = %v, want ASK", err)
	}
	if ask.TargetNode != dst {
		t.Fatalf("ASK target = %s, want %s", ask.TargetNode, dst)
	}

	// Destination needs ASKING to read the imported multi-keys.
	var moved *MovedError
	if _, err := target.Session().MGet(keys...); !errors.As(err, &moved) {
		t.Fatalf("importing MGet without ASKING = %v, want MOVED", err)
	}
	imp := target.Session()
	imp.Asking()
	if _, err := imp.MGet(keys...); err != nil {
		t.Fatalf("importing MGet with ASKING: %v", err)
	}
}
