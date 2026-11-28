package rediscluster

import (
	"errors"
	"testing"
	"time"
)

func newClientCluster(t *testing.T) (*Cluster, *Client) {
	t.Helper()
	cluster := newTestCluster(t, "10.0.0.1:6379", "10.0.0.2:6379", "10.0.0.3:6379")
	client, err := NewClient(cluster, ClientConfig{MinBackoff: time.Millisecond, MaxBackoff: 5 * time.Millisecond})
	if err != nil {
		t.Fatalf("NewClient: %v", err)
	}
	t.Cleanup(client.Close)
	return cluster, client
}

func TestClientBasicRouting(t *testing.T) {
	cluster, client := newClientCluster(t)

	key := "routed"
	owner := cluster.SlotOwner(Slot(key))
	if client.SlotTarget(Slot(key)) != owner {
		t.Fatalf("seeded table wrong: %s != %s", client.SlotTarget(Slot(key)), owner)
	}

	if err := client.Set(key, "hello"); err != nil {
		t.Fatalf("client Set: %v", err)
	}
	value, err := client.Get(key)
	if err != nil || value != "hello" {
		t.Fatalf("client Get = (%q,%v)", value, err)
	}

	if err := client.MSet(map[string]string{"{g}1": "a", "{g}2": "b"}); err != nil {
		t.Fatalf("client MSet: %v", err)
	}
	values, err := client.MGet("{g}1", "{g}2")
	if err != nil {
		t.Fatalf("client MGet: %v", err)
	}
	if values[0] == nil || *values[0] != "a" || values[1] == nil || *values[1] != "b" {
		t.Fatalf("MGet values = %v", values)
	}

	if _, err := client.MGet("{g}1", "other"); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("client CROSSSLOT = %v", err)
	}
}

func TestClientMOVEDPermanentlyUpdatesTable(t *testing.T) {
	cluster, client := newClientCluster(t)
	key := "moved-key"
	slot := Slot(key)
	oldOwner := cluster.SlotOwner(slot)
	var newOwner string
	for _, addr := range cluster.Addrs() {
		if addr != oldOwner {
			newOwner = addr
			break
		}
	}

	// Reassign ownership with a strictly greater epoch.
	if err := cluster.ApplySlotAssignment(slot, newOwner, cluster.SlotEpoch(slot)+1); err != nil {
		t.Fatal(err)
	}

	// Stale table points at the old owner, which now bounces with MOVED.
	if client.SlotTarget(slot) != oldOwner {
		t.Fatalf("table should still be stale, got %s", client.SlotTarget(slot))
	}
	if err := client.Set(key, "v"); err != nil {
		t.Fatalf("Set after MOVED: %v", err)
	}

	// The table must now permanently point at the new owner.
	if client.SlotTarget(slot) != newOwner {
		t.Fatalf("table after MOVED = %s, want %s", client.SlotTarget(slot), newOwner)
	}
	if got, err := client.Get(key); err != nil || got != "v" {
		t.Fatalf("Get after MOVED = (%q,%v)", got, err)
	}
	stats := client.Stats()
	if stats.MOVED < 1 {
		t.Fatalf("MOVED count = %d", stats.MOVED)
	}

	// Subsequent requests go directly to the new owner without redirection.
	before := stats.MOVED
	if err := client.Set(key, "v2"); err != nil {
		t.Fatal(err)
	}
	if client.Stats().MOVED != before {
		t.Fatal("table update was not permanent")
	}
}

func TestClientASKDoesNotPolluteTable(t *testing.T) {
	cluster, client := newClientCluster(t)
	key := "{ask-flow}k"
	slot := Slot(key)
	src := cluster.SlotOwner(slot)
	var dst string
	for _, addr := range cluster.Addrs() {
		if addr != src {
			dst = addr
			break
		}
	}

	// Put the key on the source, then migrate it and start resharding.
	cluster.Node(src).localPut(key, "migrated")
	epoch, err := cluster.BeginMigration(slot, src, dst)
	if err != nil {
		t.Fatal(err)
	}
	if err := cluster.MigrateKey(slot, key); err != nil {
		t.Fatal(err)
	}

	// The slot table must remain pinned to the source during ASK routing.
	if client.SlotTarget(slot) != src {
		t.Fatalf("table = %s, want source %s", client.SlotTarget(slot), src)
	}

	got, err := client.Get(key)
	if err != nil {
		t.Fatalf("Get during migration: %v", err)
	}
	if got != "migrated" {
		t.Fatalf("Get = %q, want migrated", got)
	}

	// ASK is counted but the table is unchanged.
	stats := client.Stats()
	if stats.ASK != 1 || stats.MOVED != 0 {
		t.Fatalf("stats = %+v, want one ASK and zero MOVED", stats)
	}
	if client.SlotTarget(slot) != src {
		t.Fatalf("ASK polluted slot table: %s, want %s", client.SlotTarget(slot), src)
	}

	// A second request repeats the same ASK one-shot flow.
	if _, err := client.Get(key); err != nil {
		t.Fatalf("second Get: %v", err)
	}
	if client.Stats().ASK != 2 || client.SlotTarget(slot) != src {
		t.Fatalf("ASK must remain temporary: stats=%+v table=%s", client.Stats(), client.SlotTarget(slot))
	}

	// Completion flips ownership; the next request gets MOVED and converges.
	if err := cluster.CompleteMigration(slot); err != nil {
		t.Fatal(err)
	}
	if got, err := client.Get(key); err != nil || got != "migrated" {
		t.Fatalf("post-complete Get = (%q,%v)", got, err)
	}
	if client.SlotTarget(slot) != dst || cluster.SlotEpoch(slot) != epoch {
		t.Fatalf("post-complete table=%s epoch=%d", client.SlotTarget(slot), cluster.SlotEpoch(slot))
	}
}

func TestClientImportingMOVEDWithoutAsking(t *testing.T) {
	cluster, client := newClientCluster(t)
	key := "{imp-flow}k"
	slot := Slot(key)
	src := cluster.SlotOwner(slot)
	var dst string
	for _, addr := range cluster.Addrs() {
		if addr != src {
			dst = addr
			break
		}
	}
	cluster.Node(src).localPut(key, "x")
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}
	if err := cluster.MigrateKey(slot, key); err != nil {
		t.Fatal(err)
	}

	// Direct session against the importing node without ASKING is rejected.
	var moved *MovedError
	if _, err := cluster.Node(dst).Session().Get(key); !errors.As(err, &moved) {
		t.Fatalf("importing node without ASKING = %v, want MOVED", err)
	}
	if moved.TargetNode != src {
		t.Fatalf("protective MOVED target = %s, want source %s", moved.TargetNode, src)
	}

	// The smart client succeeds via ASK because it sends ASKING exactly once.
	if _, err := client.Get(key); err != nil {
		t.Fatalf("smart client ASK flow: %v", err)
	}
	if client.Stats().ASK != 1 {
		t.Fatalf("ASK stats = %+v", client.Stats())
	}
}

func TestClientTRYAGAINBackoffRetry(t *testing.T) {
	cluster, client := newClientCluster(t)
	keys := []string{"{retry}a", "{retry}b"}
	slot := Slot(keys[0])
	src := cluster.SlotOwner(slot)
	var dst string
	for _, addr := range cluster.Addrs() {
		if addr != src {
			dst = addr
			break
		}
	}

	cluster.Node(src).localPut(keys[0], "a")
	cluster.Node(src).localPut(keys[1], "b")
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}
	// Move one key: the multi-key request is split and must TRYAGAIN.
	if err := cluster.MigrateKey(slot, keys[1]); err != nil {
		t.Fatal(err)
	}

	hookRuns := 0
	client.cfg.BeforeRetry = func(attempt int, err error) {
		hookRuns++
		if !errors.Is(err, ErrTryAgain) {
			t.Errorf("hook error = %v, want TRYAGAIN", err)
		}
		// Finish the reshard during the first backoff so the retry converges.
		if hookRuns == 1 {
			if err := cluster.MigrateKey(slot, keys[0]); err != nil {
				t.Errorf("drain key: %v", err)
			}
			if err := cluster.CompleteMigration(slot); err != nil {
				t.Errorf("complete: %v", err)
			}
		}
	}

	values, err := client.MGet(keys...)
	if err != nil {
		t.Fatalf("MGet with TRYAGAIN retry: %v", err)
	}
	if values[0] == nil || *values[0] != "a" || values[1] == nil || *values[1] != "b" {
		t.Fatalf("values = %v", values)
	}
	stats := client.Stats()
	if stats.TRYAGAIN != 1 || stats.Retries != 1 || hookRuns != 1 {
		t.Fatalf("retry stats = %+v hookRuns=%d", stats, hookRuns)
	}
}

func TestClientMultiKeyAllGoneUsesASK(t *testing.T) {
	cluster, client := newClientCluster(t)
	keys := []string{"{gone}a", "{gone}b"}
	slot := Slot(keys[0])
	src := cluster.SlotOwner(slot)
	dst := cluster.Addrs()[0]
	if dst == src {
		dst = cluster.Addrs()[1]
	}
	for i, key := range keys {
		cluster.Node(src).localPut(key, itoa(i))
	}
	if _, err := cluster.BeginMigration(slot, src, dst); err != nil {
		t.Fatal(err)
	}
	for _, key := range keys {
		if err := cluster.MigrateKey(slot, key); err != nil {
			t.Fatal(err)
		}
	}

	// All keys moved: the source answers ASK and the client sends ASKING +
	// MGET to the target, still without touching its slot table.
	values, err := client.MGet(keys...)
	if err != nil {
		t.Fatalf("all-gone MGet: %v", err)
	}
	if values[0] == nil || values[1] == nil {
		t.Fatalf("values = %v", values)
	}
	if client.SlotTarget(slot) != src || client.Stats().MOVED != 0 {
		t.Fatalf("ASK flow polluted table: table=%s stats=%+v", client.SlotTarget(slot), client.Stats())
	}
}
