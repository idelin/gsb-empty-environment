package rediscluster

import (
	"errors"
	"sync"
	"testing"
	"time"
)

func TestRouterLocalRoutingAndCrossSlot(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	router := NewRouter(cluster)
	key := keyForSlot(t, 100)

	if owner := router.CachedSlotOwner(100); owner != nodes[0].Addr() {
		t.Fatalf("initial cache owner = %q", owner)
	}
	if err := router.Set(key, "hello"); err != nil {
		t.Fatalf("SET: %v", err)
	}
	value, found, err := router.Get(key)
	if err != nil || !found || value != "hello" {
		t.Fatalf("GET = (%q,%v,%v)", value, found, err)
	}

	first, second := findCrossSlotKeys()
	if _, err := router.MGet(first, second); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("router MGET cross-slot err = %v", err)
	}
	if err := router.MSet(Item{Key: first, Value: "1"}, Item{Key: second, Value: "2"}); !errors.Is(err, ErrCrossSlot) {
		t.Fatalf("router MSET cross-slot err = %v", err)
	}
}

func TestRouterMSetHashTagColocation(t *testing.T) {
	cluster, _ := newTestCluster(t)
	router := NewRouter(cluster)

	items := []Item{
		{Key: "{cart:42}.item1", Value: "a"},
		{Key: "{cart:42}.item2", Value: "b"},
		{Key: "{cart:42}.item3", Value: "c"},
	}
	slot := HashSlot(items[0].Key)
	owner, ok := cluster.NodeByAddr(router.CachedSlotOwner(slot))
	if !ok {
		t.Fatalf("slot %d has no cached owner", slot)
	}

	if err := router.MSet(items...); err != nil {
		t.Fatalf("colocated MSET: %v", err)
	}
	got, err := router.MGet(items[0].Key, items[1].Key, items[2].Key)
	if err != nil {
		t.Fatalf("colocated MGET: %v", err)
	}
	if len(got) != 3 {
		t.Fatalf("got %d items, want 3", len(got))
	}
	for i, item := range got {
		if !item.Found || item.Value != items[i].Value {
			t.Fatalf("item %d = %+v, want %+v", i, item, items[i])
		}
	}
	if owner.DataSize() < 3 {
		t.Fatalf("owner did not store all tagged keys")
	}
	// All three keys really share one slot.
	for _, item := range items {
		if HashSlot(item.Key) != slot {
			t.Fatalf("key %q escaped slot %d", item.Key, slot)
		}
	}
}

func TestRouterAskRedirectDoesNotPolluteCache(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	router := NewRouter(cluster)
	slot := 100
	key := keyForSlot(t, slot)

	if err := router.Set(key, "v"); err != nil {
		t.Fatalf("seed SET: %v", err)
	}
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if err := cluster.MigrateKey(slot, key, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}

	// Cache still points at the source; the source returns ASK and the router
	// retries on the target with ASKING, transparently returning the value.
	if owner := router.CachedSlotOwner(slot); owner != src.Addr() {
		t.Fatalf("cache changed before redirection: %q", owner)
	}
	value, found, err := router.Get(key)
	if err != nil || !found || value != "v" {
		t.Fatalf("routed GET = (%q,%v,%v)", value, found, err)
	}
	if owner := router.CachedSlotOwner(slot); owner != src.Addr() {
		t.Fatalf("ASK redirection polluted slot cache: %q", owner)
	}

	// The target only admitted the request because ASKING was supplied:
	// a direct session without ASKING is rejected with MOVED.
	_, err = dst.Execute(dst.NewSession(), NewGet(key))
	wantRedirect(t, err, RedirectMoved, slot, src.Addr())
}

func TestRouterMovedRefreshesCache(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	router := NewRouter(cluster)
	slot := 100
	key := keyForSlot(t, slot)
	if err := router.Set(key, "v"); err != nil {
		t.Fatalf("seed: %v", err)
	}

	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if _, err := cluster.MigrateRemainingKeys(slot, src, dst); err != nil {
		t.Fatalf("move: %v", err)
	}
	if _, err := cluster.SetSlotNode(slot, src, dst); err != nil {
		t.Fatalf("commit: %v", err)
	}

	// Stale cache still points at src; post-cutover src issues MOVED to dst.
	if owner := router.CachedSlotOwner(slot); owner != src.Addr() {
		t.Fatalf("unexpected cache owner %q", owner)
	}
	value, found, err := router.Get(key)
	if err != nil || !found || value != "v" {
		t.Fatalf("GET after cut-over = (%q,%v,%v)", value, found, err)
	}
	if owner := router.CachedSlotOwner(slot); owner != dst.Addr() {
		t.Fatalf("MOVED did not refresh cache: %q", owner)
	}

	// The next request routes straight to the new owner with no redirection.
	if err := router.Set(key, "v2"); err != nil {
		t.Fatalf("SET to new owner: %v", err)
	}
	if value, _, _ := router.Get(key); value != "v2" {
		t.Fatalf("updated value = %q", value)
	}
}

func TestRouterTryAgainRetriesAndSucceeds(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	var once sync.Once
	router := NewRouter(cluster,
		WithTryAgainRetries(5),
		WithBackoff(func(int) time.Duration { return time.Nanosecond }),
		WithSleeper(func(time.Duration) {
			// Finish the migration on the first backoff so the retry succeeds.
			once.Do(func() {
				if _, err := cluster.SetSlotNode(100, src, dst); err != nil {
					t.Errorf("commit during backoff: %v", err)
				}
			})
		}),
	)
	keys := keysForSlot(t, 100, 3)
	if err := router.MSet(
		Item{Key: keys[0], Value: "a"},
		Item{Key: keys[1], Value: "b"},
		Item{Key: keys[2], Value: "c"},
	); err != nil {
		t.Fatalf("seed MSET: %v", err)
	}
	if err := cluster.BeginSlotMigration(100, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}

	items, err := router.MGet(keys...)
	if err != nil {
		t.Fatalf("MGET after retry: %v", err)
	}
	if len(items) != 3 {
		t.Fatalf("items = %d", len(items))
	}
}

func TestRouterTryAgainExhausted(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	router := NewRouter(cluster,
		WithTryAgainRetries(2),
		WithBackoff(func(int) time.Duration { return time.Nanosecond }),
		WithSleeper(func(time.Duration) {}),
	)
	keys := keysForSlot(t, 100, 2)
	if err := router.MSet(
		Item{Key: keys[0], Value: "a"},
		Item{Key: keys[1], Value: "b"},
	); err != nil {
		t.Fatalf("seed: %v", err)
	}
	if err := cluster.BeginSlotMigration(100, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	_, err := router.MGet(keys...)
	if !errors.Is(err, ErrTryAgainExhausted) {
		t.Fatalf("err = %v, want ErrTryAgainExhausted", err)
	}
}

func TestRouterRedirectLoopGuard(t *testing.T) {
	// Build a cluster whose slot table forms a permanent MOVED cycle: each
	// node believes another node owns slot 7, so following MOVED never ends.
	cluster := NewCluster()
	a := cluster.AddNode("loop-a", "10.0.0.1:7001")
	b := cluster.AddNode("loop-b", "10.0.0.2:7002")
	c := cluster.AddNode("loop-c", "10.0.0.3:7003")

	epoch := uint64(100)
	cycle := map[*Node]string{a: b.Addr(), b: c.Addr(), c: a.Addr()}
	for node, ownerAddr := range cycle {
		node.mu.Lock()
		node.slots[7] = slotClaim{ownerAddr: ownerAddr, epoch: epoch}
		node.mu.Unlock()
	}

	router := NewRouter(cluster, WithSleeper(func(time.Duration) {}))
	key := keyForSlot(t, 7)
	_, _, err := router.Get(key)
	if !errors.Is(err, ErrRedirectLoop) {
		t.Fatalf("err = %v, want ErrRedirectLoop", err)
	}
}

func TestRouterFollowsAskThenMovedChain(t *testing.T) {
	cluster, nodes := newTestCluster(t)
	src, dst := nodes[0], nodes[1]
	router := NewRouter(cluster)
	slot := 100
	key := keyForSlot(t, slot)
	if err := router.Set(key, "v"); err != nil {
		t.Fatalf("seed: %v", err)
	}

	// Arm migration and move the key, so src answers ASK. Meanwhile give dst a
	// stale view that still points at src for a different owner entry is not
	// needed: dst is IMPORTING and admits with ASKING, which is the normal ASK
	// success path already covered. Here additionally verify cache correctness
	// after the later MOVED cut-over following an ASK-shaped request.
	if err := cluster.BeginSlotMigration(slot, src, dst); err != nil {
		t.Fatalf("begin: %v", err)
	}
	if err := cluster.MigrateKey(slot, key, src, dst); err != nil {
		t.Fatalf("MigrateKey: %v", err)
	}
	if _, _, err := router.Get(key); err != nil {
		t.Fatalf("ASK-routed GET: %v", err)
	}

	if _, err := cluster.SetSlotNode(slot, src, dst); err != nil {
		t.Fatalf("commit: %v", err)
	}
	if _, _, err := router.Get(key); err != nil {
		t.Fatalf("post-cutover GET: %v", err)
	}
	if owner := router.CachedSlotOwner(slot); owner != dst.Addr() {
		t.Fatalf("cache owner = %q, want %q", owner, dst.Addr())
	}
}
