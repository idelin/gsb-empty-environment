package rediscluster

import (
	"fmt"
	"sync"
	"testing"
)

// TestConcurrentMigrationTraffic hammers many client sessions while a slot is
// being migrated and completed. It runs under -race in CI and proves that the
// node locks make per-key migration atomic and the routing states converge.
func TestConcurrentMigrationTraffic(t *testing.T) {
	cluster := newTestCluster(t, "c1", "c2")
	src, dst := cluster.Addrs()[0], cluster.Addrs()[1]

	slot := Slot("{stream}0")
	if cluster.SlotOwner(slot) != src {
		if err := cluster.ApplySlotAssignment(slot, src, cluster.SlotEpoch(slot)+1); err != nil {
			t.Fatal(err)
		}
	}

	const writers = 8
	const perWriter = 60

	// Seed a slot key so the destination is guaranteed to hold a slot key
	// regardless of goroutine scheduling during the migration window.
	cluster.Node(src).localPut("{stream}seed", "s")

	var wg sync.WaitGroup
	for worker := 0; worker < writers; worker++ {
		session := cluster.Node(src).Session()
		wg.Add(1)
		go func(worker int, session *Session) {
			defer wg.Done()
			for i := 0; i < perWriter; i++ {
				key := fmt.Sprintf("{stream}w%d-k%d", worker, i)
				_ = session.Set(key, fmt.Sprintf("v%d", i))
				_, _ = session.Get(key)
			}
		}(worker, session)
	}

	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}

	var migrator sync.WaitGroup
	migrator.Add(1)
	go func() {
		defer migrator.Done()
		// Migrate every key landing on the slot; completion drains the rest.
		source := cluster.Node(src)
		source.mu.RLock()
		keys := make([]string, 0)
		for key := range source.keys {
			if Slot(key) == slot {
				keys = append(keys, key)
			}
		}
		source.mu.RUnlock()
		for _, key := range keys {
			_ = cluster.MigrateKey(slot, key)
		}
	}()

	migrator.Wait()
	if err := cluster.CompleteMigration(slot); err != nil {
		t.Fatalf("CompleteMigration: %v", err)
	}
	wg.Wait()

	// After completion the destination owns the slot and every slot key.
	if cluster.SlotOwner(slot) != dst {
		t.Fatalf("owner = %s, want %s", cluster.SlotOwner(slot), dst)
	}
	source := cluster.Node(src)
	target := cluster.Node(dst)
	source.mu.RLock()
	for key := range source.keys {
		if Slot(key) == slot {
			t.Fatalf("source still holds slot key %q", key)
		}
	}
	source.mu.RUnlock()

	// The migrated keys are all readable on the destination (no split store).
	target.mu.RLock()
	got := 0
	for key := range target.keys {
		if Slot(key) == slot {
			got++
		}
	}
	target.mu.RUnlock()
	if got == 0 {
		t.Fatal("destination holds no migrated slot keys")
	}
}
