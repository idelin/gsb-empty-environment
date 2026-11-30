package rediscluster

import (
	"errors"
	"runtime"
	"sort"
	"sync"
	"testing"
)

func TestBeginMigrationValidation(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	a, b, c := nodes[0], nodes[1], nodes[2]

	if err := cluster.BeginSlotMigration(SlotCount, a, b); !errors.Is(err, ErrSlotOutOfRange) {
		t.Fatalf("range err = %v", err)
	}
	if err := cluster.BeginSlotMigration(100, a, a); !errors.Is(err, ErrSameNode) {
		t.Fatalf("same node err = %v", err)
	}
	// Slot 100 belongs to a, so starting from b must fail.
	if err := cluster.BeginSlotMigration(100, b, c); !errors.Is(err, ErrSlotNotOwnedBySource) {
		t.Fatalf("ownership err = %v", err)
	}

	if err := cluster.BeginSlotMigration(100, a, b); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if err := cluster.BeginSlotMigration(100, a, c); !errors.Is(err, ErrMigrationActive) {
		t.Fatalf("double begin err = %v", err)
	}

	mig, imp := a.MigrationState(100)
	if mig != b.Addr() || imp != "" {
		t.Fatalf("source state = (%q,%q)", mig, imp)
	}
	mig, imp = b.MigrationState(100)
	if imp != a.Addr() || mig != "" {
		t.Fatalf("target state = (%q,%q)", mig, imp)
	}
}

func TestMigrateKeyValidationAndAtomicity(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	key := keyForSlot(t, slot)

	// Migration not active yet.
	if err := cluster.MigrateKey(slot, key, src, dst); !errors.Is(err, ErrMigrationNotActive) {
		t.Fatalf("inactive err = %v", err)
	}

	if _, err := src.Execute(src.NewSession(), NewSet(key, "payload")); err != nil {
		t.Fatalf("seed: %v", err)
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}

	if err := cluster.MigrateKey(slot, keyNotForSlot(t, slot), src, dst); !errors.Is(err, ErrInvalidSlotKey) {
		t.Fatalf("slot mismatch err = %v", err)
	}
	if err := cluster.MigrateKey(slot, absentKeyForSlot(t, slot), src, dst); !errors.Is(err, ErrKeyNotFound) {
		t.Fatalf("missing key err = %v", err)
	}

	if err := cluster.MigrateKey(slot, key, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	if _, ok := src.LocalGet(key); ok {
		t.Fatalf("source still holds migrated key")
	}
	if value, ok := dst.LocalGet(key); !ok || value != "payload" {
		t.Fatalf("destination holds (%q,%v), want payload/true", value, ok)
	}
	// Migrating twice reports NOKEY instead of silently resurrecting state.
	if err := cluster.MigrateKey(slot, key, src, dst); !errors.Is(err, ErrKeyNotFound) {
		t.Fatalf("double migrate err = %v", err)
	}
}

func TestMigrateRemainingKeys(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 100
	keys := keysForSlot(t, slot, 5)
	for _, key := range keys {
		if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
			t.Fatalf("seed: %v", err)
		}
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	moved, err := cluster.MigrateRemainingKeys(slot, src, dst)
	if err != nil {
		t.Fatalf("MigrateRemainingKeys: %v", err)
	}
	if moved != len(keys) || src.DataSize() != 0 || dst.DataSize() != len(keys) {
		t.Fatalf("moved=%d srcSize=%d dstSize=%d", moved, src.DataSize(), dst.DataSize())
	}
}

func TestSetSlotNodeCommitsAndClearsState(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst, witness := nodes[0], nodes[1], nodes[2]
	slot := 100
	key := keyForSlot(t, slot)
	if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
		t.Fatalf("seed: %v", err)
	}

	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if err := cluster.MigrateKey(slot, key, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}

	beforeEpoch := cluster.CurrentEpoch()
	epoch, err := cluster.SetSlotNode(slot, src, dst)
	if err != nil {
		t.Fatalf("SetSlotNode: %v", err)
	}
	if epoch <= beforeEpoch {
		t.Fatalf("epoch %d not greater than previous %d", epoch, beforeEpoch)
	}

	for _, node := range []*Node{src, dst} {
		mig, imp := node.MigrationState(slot)
		if mig != "" || imp != "" {
			t.Fatalf("node %s kept migration state (%q,%q)", node.id, mig, imp)
		}
		view, ok := node.SlotView(slot)
		if !ok || view.OwnerAddr != dst.Addr() || view.Epoch != epoch {
			t.Fatalf("node %s view = %+v ok=%v", node.id, view, ok)
		}
		if node.ConfigEpoch() != epoch {
			t.Fatalf("node %s configEpoch = %d, want %d", node.id, node.ConfigEpoch(), epoch)
		}
	}

	// Witness still holds the stale owner until gossip propagates the claim.
	view, _ := witness.SlotView(slot)
	if view.OwnerAddr != src.Addr() {
		t.Fatalf("witness unexpectedly already converged: %+v", view)
	}

	// Committing twice fails because transient state is gone.
	if _, err := cluster.SetSlotNode(slot, src, dst); !errors.Is(err, ErrMigrationNotActive) {
		t.Fatalf("double commit err = %v", err)
	}
}

func TestGossipConvergesOnHigherEpoch(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst, witness := nodes[0], nodes[1], nodes[2]
	slot := 100
	keys := keysForSlot(t, slot, 4)
	for _, key := range keys {
		if _, err := src.Execute(src.NewSession(), NewSet(key, "v")); err != nil {
			t.Fatalf("seed: %v", err)
		}
	}

	// Before gossip the witness still believes the source owns the slot.
	preGossip, _ := witness.SlotView(slot)
	if preGossip.OwnerAddr != src.Addr() {
		t.Fatalf("witness pre-gossip owner = %q, want %q", preGossip.OwnerAddr, src.Addr())
	}

	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if _, err := cluster.MigrateRemainingKeys(slot, src, dst); err != nil {
		t.Fatalf("move all: %v", err)
	}
	commitEpoch, err := cluster.SetSlotNode(slot, src, dst)
	if err != nil {
		t.Fatalf("commit: %v", err)
	}

	cluster.GossipTick()
	for _, node := range nodes {
		view, ok := node.SlotView(slot)
		if !ok || view.OwnerAddr != dst.Addr() || view.Epoch != commitEpoch {
			t.Fatalf("node %s view after gossip = %+v ok=%v", node.id, view, ok)
		}
	}

	// A second tick is idempotent: convergence is stable, no flapping owner.
	cluster.GossipTick()
	if owner, _ := cluster.SlotOwner(slot); owner != dst.Addr() {
		t.Fatalf("owner flapped to %q", owner)
	}
	// The migrated data is fully served by the new owner without redirection.
	session := dst.NewSession()
	result, err := dst.Execute(session, NewMGet(keys...))
	if err != nil {
		t.Fatalf("post-cutover MGET: %v", err)
	}
	for _, item := range result.Items {
		if !item.Found {
			t.Fatalf("key %s missing on new owner", item.Key)
		}
	}
}

func TestGossipRejectsStaleEpoch(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	slot := 200

	current, ok := src.SlotView(slot)
	if !ok {
		t.Fatalf("slot not initialized")
	}

	// Forge a stale claim with an epoch below the installed one.
	stale := NodeView{
		NodeID: "attacker",
		Addr:   dst.Addr(),
		Epoch:  current.Epoch,
		SlotView: map[int]OwnerEpoch{
			slot: {OwnerAddr: dst.Addr(), Epoch: current.Epoch - 1},
		},
	}
	GossipExchange(src, stale)
	view, _ := src.SlotView(slot)
	if view.OwnerAddr != current.OwnerAddr {
		t.Fatalf("stale epoch overwrote owner: %+v", view)
	}

	// An equal-epoch conflicting claim must also be ignored; only a strictly
	// higher epoch is allowed to move the slot.
	equal := NodeView{
		NodeID:   "rival",
		Addr:     dst.Addr(),
		Epoch:    current.Epoch,
		SlotView: map[int]OwnerEpoch{slot: {OwnerAddr: dst.Addr(), Epoch: current.Epoch}},
	}
	GossipExchange(src, equal)
	view, _ = src.SlotView(slot)
	if view.OwnerAddr != current.OwnerAddr {
		t.Fatalf("equal epoch overwrote owner: %+v", view)
	}

	higher := NodeView{
		NodeID:   "authoritative",
		Addr:     dst.Addr(),
		Epoch:    current.Epoch + 10,
		SlotView: map[int]OwnerEpoch{slot: {OwnerAddr: dst.Addr(), Epoch: current.Epoch + 10}},
	}
	GossipExchange(src, higher)
	view, _ = src.SlotView(slot)
	if view.OwnerAddr != dst.Addr() || view.Epoch != current.Epoch+10 {
		t.Fatalf("higher epoch not accepted: %+v", view)
	}

	// The cluster-wide merged table applies the same highest-epoch rule.
	cluster.GossipTick()
	owner, ok := cluster.SlotOwner(slot)
	if !ok || owner != dst.Addr() {
		t.Fatalf("cluster owner = (%q,%v), want %q", owner, ok, dst.Addr())
	}
}

func TestConcurrentMigrationsConvergeWithoutSplitBrain(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	a, b := nodes[0], nodes[1]

	const iterations = 25
	var wg sync.WaitGroup
	commits := make(chan uint64, iterations*2)

	// Two workers ping-pong ownership of slot 100. The global currentEpoch
	// counter and migrationLock serialize each cut-over; afterwards every
	// committed owner must carry a strictly increasing epoch.
	migrate := func(from, to *Node) {
		defer wg.Done()
		for done := 0; done < iterations; {
			_, epoch, err := cluster.MigrateSlot(100, from, to)
			if errors.Is(err, ErrSlotNotOwnedBySource) {
				// The other worker currently owns the slot; yield and retry.
				runtime.Gosched()
				continue
			}
			if err != nil {
				t.Errorf("MigrateSlot: %v", err)
				return
			}
			commits <- epoch
			done++
		}
	}

	wg.Add(2)
	go migrate(a, b)
	go migrate(b, a)
	wg.Wait()
	close(commits)

	epochs := make([]uint64, 0, iterations*2)
	count := 0
	for epoch := range commits {
		epochs = append(epochs, epoch)
		count++
	}
	if count != iterations*2 {
		t.Fatalf("commits = %d, want %d", count, iterations*2)
	}
	sort.Slice(epochs, func(i, j int) bool { return epochs[i] < epochs[j] })
	for i := 1; i < len(epochs); i++ {
		if epochs[i] == epochs[i-1] {
			t.Fatalf("duplicated commit epoch %d: two owners committed with the same configEpoch", epochs[i])
		}
		if epochs[i] <= epochs[i-1] {
			t.Fatalf("commit epochs not strictly increasing: %d -> %d", epochs[i-1], epochs[i])
		}
	}
	if epochs[len(epochs)-1] != cluster.CurrentEpoch() {
		t.Fatalf("last commit epoch %d != cluster currentEpoch %d", epochs[len(epochs)-1], cluster.CurrentEpoch())
	}

	cluster.GossipTick()
	owners := make(map[string]int)
	for _, node := range nodes {
		view, ok := node.SlotView(100)
		if !ok {
			t.Fatalf("node %s missing slot view", node.id)
		}
		owners[view.OwnerAddr]++
	}
	if len(owners) != 1 {
		t.Fatalf("split-brain slot owners after gossip: %v", owners)
	}
}

func TestAssignSlotsIsGlobalMonotonicEpoch(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	first := cluster.CurrentEpoch()
	epoch, err := cluster.AssignSlots(nodes[2], []int{42, 43, 44})
	if err != nil {
		t.Fatalf("AssignSlots: %v", err)
	}
	if epoch <= first {
		t.Fatalf("epoch %d <= previous %d", epoch, first)
	}
	for _, slot := range []int{42, 43, 44} {
		for _, node := range nodes {
			view, ok := node.SlotView(slot)
			if !ok || view.OwnerAddr != nodes[2].Addr() || view.Epoch != epoch {
				t.Fatalf("node %s slot %d view = %+v ok=%v", node.id, slot, view, ok)
			}
		}
	}
}
