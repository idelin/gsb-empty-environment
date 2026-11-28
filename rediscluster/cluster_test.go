package rediscluster

import (
	"errors"
	"testing"
)

func keysInSlot(slot, count int) []string {
	var keys []string
	for i := 0; len(keys) < count; i++ {
		key := "key" + string(rune('a'+i)) + ":" + itoa(i)
		if Slot(key) == slot {
			keys = append(keys, key)
		}
	}
	return keys
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	return string(buf[pos:])
}

func TestAssignSlotsCoversAllSlots(t *testing.T) {
	cluster := newTestCluster(t, "a", "b", "c")
	seen := map[string]int{}
	for slot := 0; slot < HashSlots; slot++ {
		owner := cluster.SlotOwner(slot)
		if owner == "" {
			t.Fatalf("slot %d has no owner", slot)
		}
		seen[owner]++
		for _, addr := range cluster.Addrs() {
			node := cluster.Node(addr)
			if addr == owner {
				if node.SlotState(slot) != Owned {
					t.Fatalf("owner %s slot %d state = %s", addr, slot, node.SlotState(slot))
				}
			} else if node.SlotState(slot) != Remote {
				t.Fatalf("non-owner %s slot %d state = %s", addr, slot, node.SlotState(slot))
			}
		}
	}
	if len(seen) != 3 {
		t.Fatalf("owners = %v", seen)
	}
}

func TestMigrationLifecycleAndConvergence(t *testing.T) {
	cluster := newTestCluster(t, "src:6379", "dst:6379")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]

	// Seed several keys on a src-owned slot.
	var slot int
	for s := 0; s < HashSlots; s++ {
		if cluster.SlotOwner(s) == src {
			slot = s
			break
		}
	}
	keys := keysInSlot(slot, 4)
	source := cluster.Node(src)
	target := cluster.Node(dst)
	for i, key := range keys {
		source.localPut(key, "v"+itoa(i))
	}

	epoch, err := cluster.BeginMigration(slot, src, dst)
	if err != nil {
		t.Fatalf("BeginMigration: %v", err)
	}
	if epoch != cluster.CurrentEpoch() {
		t.Fatalf("migration epoch %d != current %d", epoch, cluster.CurrentEpoch())
	}
	if source.SlotState(slot) != Migrating || target.SlotState(slot) != Importing {
		t.Fatalf("transient states = %s/%s", source.SlotState(slot), target.SlotState(slot))
	}
	if source.SlotPeer(slot) != dst || target.SlotPeer(slot) != src {
		t.Fatal("migration peers not wired correctly")
	}

	// Atomic per-key migration.
	if err := cluster.MigrateKey(slot, keys[0]); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	if _, ok := source.localGet(keys[0]); ok {
		t.Fatal("source still holds migrated key")
	}
	if value, ok := target.localGet(keys[0]); !ok || value != "v0" {
		t.Fatalf("destination key = (%q,%v)", value, ok)
	}
	if err := cluster.MigrateKey(slot, keys[0]); !errors.Is(err, ErrNoSuchKey) {
		t.Fatalf("double MigrateKey = %v, want ErrNoSuchKey", err)
	}

	// Completion drains remaining keys and atomically switches ownership.
	if err := cluster.CompleteMigration(slot); err != nil {
		t.Fatalf("CompleteMigration: %v", err)
	}
	if cluster.SlotOwner(slot) != dst || cluster.SlotEpoch(slot) != epoch {
		t.Fatalf("post-complete owner/epoch = %s/%d", cluster.SlotOwner(slot), cluster.SlotEpoch(slot))
	}
	if source.SlotState(slot) != Remote || target.SlotState(slot) != Owned {
		t.Fatalf("post-complete states = %s/%s", source.SlotState(slot), target.SlotState(slot))
	}
	for i, key := range keys {
		value, ok := target.localGet(key)
		if !ok || value != "v"+itoa(i) {
			t.Fatalf("key %s lost: (%q,%v)", key, value, ok)
		}
		if _, ok := source.localGet(key); ok {
			t.Fatalf("source retained key %s", key)
		}
	}
	if source.KeyCount() != 0 || target.KeyCount() != len(keys) {
		t.Fatalf("counts src=%d dst=%d", source.KeyCount(), target.KeyCount())
	}
}

func TestCancelMigrationRollbackZeroLoss(t *testing.T) {
	cluster := newTestCluster(t, "src:6379", "dst:6379")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]

	var slot int
	for s := 0; s < HashSlots; s++ {
		if cluster.SlotOwner(s) == src {
			slot = s
			break
		}
	}
	keys := keysInSlot(slot, 3)
	source := cluster.Node(src)
	target := cluster.Node(dst)
	original := map[string]string{}
	for i, key := range keys {
		value := "v" + itoa(i)
		source.localPut(key, value)
		original[key] = value
	}

	beforeEpoch := cluster.SlotEpoch(slot)
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}
	if err := cluster.MigrateKey(slot, keys[0]); err != nil {
		t.Fatal(err)
	}
	if err := cluster.MigrateKey(slot, keys[1]); err != nil {
		t.Fatal(err)
	}

	if err := cluster.CancelMigration(slot); err != nil {
		t.Fatalf("CancelMigration: %v", err)
	}

	// Ownership stays with src, transient markers cleared, epoch unchanged.
	if cluster.SlotOwner(slot) != src || cluster.SlotEpoch(slot) != beforeEpoch {
		t.Fatalf("rollback owner/epoch = %s/%d", cluster.SlotOwner(slot), cluster.SlotEpoch(slot))
	}
	if source.SlotState(slot) != Owned || target.SlotState(slot) != Remote {
		t.Fatalf("rollback states = %s/%s", source.SlotState(slot), target.SlotState(slot))
	}
	if target.KeyCount() != 0 {
		t.Fatalf("destination still holds %d keys", target.KeyCount())
	}
	for key, want := range original {
		value, ok := source.localGet(key)
		if !ok || value != want {
			t.Fatalf("rolled-back key %s = (%q,%v), want %q", key, value, ok, want)
		}
	}

	// A second cancel reports that no migration is active.
	if err := cluster.CancelMigration(slot); !errors.Is(err, ErrNotMigrating) {
		t.Fatalf("second cancel = %v, want ErrNotMigrating", err)
	}
}

func TestConfigEpochArbitration(t *testing.T) {
	cluster := newTestCluster(t, "node-a", "node-b", "node-c")
	slot := 0
	base := cluster.SlotEpoch(slot)

	// Equal and lower epochs are rejected: ownership only moves forward.
	if err := cluster.ApplySlotAssignment(slot, "node-b", base); !errors.Is(err, ErrStaleEpoch) {
		t.Fatalf("equal epoch = %v, want ErrStaleEpoch", err)
	}
	if err := cluster.ApplySlotAssignment(slot, "node-b", 0); !errors.Is(err, ErrStaleEpoch) {
		t.Fatalf("lower epoch = %v, want ErrStaleEpoch", err)
	}

	// Greater epoch accepted and broadcast.
	if err := cluster.ApplySlotAssignment(slot, "node-b", base+1); err != nil {
		t.Fatalf("greater epoch: %v", err)
	}
	if cluster.SlotOwner(slot) != "node-b" || cluster.SlotEpoch(slot) != base+1 {
		t.Fatalf("assignment = %s/%d", cluster.SlotOwner(slot), cluster.SlotEpoch(slot))
	}
	if cluster.Node("node-a").SlotState(slot) != Remote {
		t.Fatal("assignment not broadcast to peers")
	}

	// Re-applying the same epoch cannot move ownership again.
	if err := cluster.ApplySlotAssignment(slot, "node-c", base+1); !errors.Is(err, ErrStaleEpoch) {
		t.Fatalf("repeated equal epoch = %v, want ErrStaleEpoch", err)
	}

	// Equal-epoch failover conflict is resolved deterministically by node id.
	winner, epoch, err := cluster.ResolveEpochConflict(slot, "node-a", "node-c")
	if err != nil {
		t.Fatalf("ResolveEpochConflict: %v", err)
	}
	if winner != "node-c" {
		t.Fatalf("conflict winner = %s, want node-c (largest id)", winner)
	}
	if epoch <= base+1 || cluster.SlotEpoch(slot) != epoch || cluster.SlotOwner(slot) != winner {
		t.Fatalf("post-conflict owner/epoch = %s/%d", cluster.SlotOwner(slot), cluster.SlotEpoch(slot))
	}

	// Swapping the call order must converge on the same winner.
	winner2, _, err := cluster.ResolveEpochConflict(slot, "node-c", "node-a")
	if err != nil || winner2 != winner {
		t.Fatalf("order-sensitive conflict: winner=%s err=%v", winner2, err)
	}

	if err := cluster.ApplySlotAssignment(slot, "unknown", base+2); !errors.Is(err, ErrUnknownNode) {
		t.Fatalf("unknown node = %v, want ErrUnknownNode", err)
	}
}

func TestFailoverConvergenceAndGuard(t *testing.T) {
	cluster := newTestCluster(t, "m1", "m2", "m3")
	oldMaster := "m1"
	var moved []int
	for slot := 0; slot < HashSlots; slot++ {
		if cluster.SlotOwner(slot) == oldMaster {
			moved = append(moved, slot)
		}
	}
	if len(moved) == 0 {
		t.Fatal("old master owns no slots")
	}

	epoch, err := cluster.Failover(oldMaster, "m2")
	if err != nil {
		t.Fatalf("Failover: %v", err)
	}
	for _, slot := range moved {
		if cluster.SlotOwner(slot) != "m2" || cluster.SlotEpoch(slot) != epoch {
			t.Fatalf("slot %d owner/epoch = %s/%d", slot, cluster.SlotOwner(slot), cluster.SlotEpoch(slot))
		}
		if cluster.Node("m1").SlotState(slot) != Remote ||
			cluster.Node("m2").SlotState(slot) != Owned {
			t.Fatalf("slot %d states wrong after failover", slot)
		}
	}

	// A failover while a migration is active is refused.
	if _, err := cluster.BeginMigration(moved[0], "m2", "m3"); err != nil {
		t.Fatal(err)
	}
	if _, err := cluster.Failover("m2", "m1"); !errors.Is(err, ErrMigrationInProgress) {
		t.Fatalf("failover during migration = %v, want ErrMigrationInProgress", err)
	}
}
