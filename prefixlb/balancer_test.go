package prefixlb

import (
	"errors"
	"testing"
	"time"
)

func newTestBalancer(t *testing.T, replicas int) *Balancer {
	t.Helper()
	b := New(DefaultConfig())
	for i := 0; i < replicas; i++ {
		id := replicaName(i)
		if err := b.AddReplica(id, true, 10, 1000); err != nil {
			t.Fatalf("add replica: %v", err)
		}
		if err := b.UpdateStatus(id, ReplicaStatus{TotalMemory: 1000}); err != nil {
			t.Fatalf("init status: %v", err)
		}
	}
	return b
}

// chainFor 为每个测试构造独立块链，避免跨用例哈希污染。
func chainFor(salt int) *blockChain {
	return newBlockChain(salt)
}

func replicaName(i int) string {
	return "r" + string(rune('0'+i))
}

func TestRouteAffinityPrefersCachedReplica(t *testing.T) {
	b := newTestBalancer(t, 3)
	blocks := chainFor(11).prefix(4)

	if err := b.ReportCache("r0", blocks); err != nil {
		t.Fatal(err)
	}

	decision, err := b.Route(Request{Key: "conv-1", Blocks: blocks, Tokens: 100})
	if err != nil {
		t.Fatal(err)
	}
	if decision.ReplicaID != "r0" {
		t.Fatalf("decision replica %s, want r0", decision.ReplicaID)
	}
	if decision.MatchedBlocks != 4 {
		t.Fatalf("matched %d, want 4", decision.MatchedBlocks)
	}
	if decision.Reason != ReasonPrefixAffinity {
		t.Fatalf("reason %s, want %s", decision.Reason, ReasonPrefixAffinity)
	}

	metrics := b.Metrics()
	if metrics.PrefixHits != 1 || metrics.TotalRequests != 1 {
		t.Fatalf("unexpected metrics: %+v", metrics)
	}
}

func TestRouteSpilloverWhenAffinityReplicaOverloaded(t *testing.T) {
	b := newTestBalancer(t, 3)
	blocks := chainFor(12).prefix(3)
	if err := b.ReportCache("r0", blocks); err != nil {
		t.Fatal(err)
	}

	// r0 队列打满（容量 10，阈值 0.85 -> 9 即过载）。
	if err := b.UpdateStatus("r0", ReplicaStatus{
		QueuedRequests: 10,
		TotalMemory:    100,
	}); err != nil {
		t.Fatal(err)
	}

	decision, err := b.Route(Request{Key: "conv-1", Blocks: blocks, Tokens: 50})
	if err != nil {
		t.Fatal(err)
	}
	if !decision.Spilled || decision.Reason != ReasonSpillover {
		t.Fatalf("expected spillover, got %+v", decision)
	}
	if decision.ReplicaID == "r0" {
		t.Fatalf("spillover still targeted overloaded r0")
	}

	// 溢流会同步更新目标副本的前缀索引（乐观写入），后续同前缀可直接亲和。
	if matched := b.CachedBlockCount(decision.ReplicaID); matched != 3 {
		t.Fatalf("spill target index blocks %d, want 3", matched)
	}
	if b.Metrics().Spillovers != 1 {
		t.Fatalf("spillover metric not recorded")
	}
}

func TestRouteConsistentHashFallback(t *testing.T) {
	b := newTestBalancer(t, 4)
	blocks := chainFor(13).prefix(5)

	first, err := b.Route(Request{Key: "stable-conv", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if first.Reason != ReasonConsistentHash {
		t.Fatalf("reason %s, want consistent_hash", first.Reason)
	}

	// 相同 key 的冷请求必须稳定路由到同一副本。
	for i := 0; i < 5; i++ {
		decision, err := b.Route(Request{Key: "stable-conv", Blocks: blocks})
		if err != nil {
			t.Fatal(err)
		}
		if decision.ReplicaID != first.ReplicaID {
			t.Fatalf("fallback unstable: %s vs %s", decision.ReplicaID, first.ReplicaID)
		}
	}
	if b.Metrics().ConsistentHashing != 6 {
		t.Fatalf("consistent hash count wrong: %+v", b.Metrics())
	}
}

func TestRouteFallbackSpillsWhenHashTargetOverloaded(t *testing.T) {
	b := newTestBalancer(t, 3)
	blocks := chainFor(14).prefix(3)

	first, err := b.Route(Request{Key: "cold", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}

	if err := b.UpdateStatus(first.ReplicaID, ReplicaStatus{
		QueuedRequests: 10,
		TotalMemory:    100,
	}); err != nil {
		t.Fatal(err)
	}

	decision, err := b.Route(Request{Key: "cold", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if !decision.Spilled {
		t.Fatalf("expected spill from overloaded hash target, got %+v", decision)
	}
	if decision.ReplicaID == first.ReplicaID {
		t.Fatal("spill landed back on overloaded target")
	}
}

func TestAllOverloadedStillReturnsLeastLoaded(t *testing.T) {
	b := newTestBalancer(t, 2)
	blocks := chainFor(15).prefix(2)
	for _, id := range []string{"r0", "r1"} {
		if err := b.UpdateStatus(id, ReplicaStatus{
			QueuedRequests: 10,
			TotalMemory:    100,
		}); err != nil {
			t.Fatal(err)
		}
	}
	decision, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatalf("all-overloaded should still route, got error %v", err)
	}
	if !decision.Spilled || decision.ReplicaID == "" {
		t.Fatalf("unexpected decision: %+v", decision)
	}
}

func TestNoAvailableReplica(t *testing.T) {
	b := New(DefaultConfig())
	if _, err := b.Route(Request{Key: "k", Blocks: chainFor(16).prefix(1)}); !errors.Is(err, ErrNoAvailableReplica) {
		t.Fatalf("err = %v, want ErrNoAvailableReplica", err)
	}
}

func TestDrainExcludesReplicaThenRestore(t *testing.T) {
	b := newTestBalancer(t, 3)
	blocks := chainFor(17).prefix(3)

	decision, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	target := decision.ReplicaID

	if err := b.BeginDrain(target); err != nil {
		t.Fatal(err)
	}
	for _, id := range b.AvailableReplicas() {
		if id == target {
			t.Fatalf("draining replica %s still routable", target)
		}
	}

	decision2, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if decision2.ReplicaID == target {
		t.Fatal("request routed to draining replica")
	}

	if err := b.EndDrain(target); err != nil {
		t.Fatal(err)
	}
	decision3, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if decision3.ReplicaID != target {
		t.Fatalf("after end-drain, hash target changed: %s want %s",
			decision3.ReplicaID, target)
	}
}

func TestRemoveReplicaClearsPrefixIndex(t *testing.T) {
	b := newTestBalancer(t, 3)
	blocks := chainFor(18).prefix(4)
	if err := b.ReportCache("r1", blocks); err != nil {
		t.Fatal(err)
	}
	if b.CachedBlockCount("r1") != 4 {
		t.Fatal("cache not registered")
	}
	if err := b.RemoveReplica("r1"); err != nil {
		t.Fatal(err)
	}

	// 重新加回后前缀索引应为空（干净冷启动）。
	if err := b.AddReplica("r1", true, 10, 1000); err != nil {
		t.Fatal(err)
	}
	if count := b.CachedBlockCount("r1"); count != 0 {
		t.Fatalf("re-added replica retained %d cached blocks", count)
	}
	if _, err := b.Route(Request{Key: "k", Blocks: blocks}); err != nil {
		t.Fatal(err)
	}
}

func TestReportEvictionUpdatesIndexAndEvent(t *testing.T) {
	b := newTestBalancer(t, 2)
	chain := chainFor(19)
	blocks := chain.prefix(5)
	if err := b.ReportCache("r0", blocks); err != nil {
		t.Fatal(err)
	}

	removed, err := b.ReportEviction("r0", chain.prefix(2), time.Time{})
	if err != nil {
		t.Fatal(err)
	}
	if removed != 5 {
		t.Fatalf("eviction removed %d, want 5", removed)
	}
	if b.CachedBlockCount("r0") != 0 {
		t.Fatal("evicted replica still has cached blocks")
	}
	events := b.EvictionEvents()
	if len(events) != 1 || events[0].ReplicaID != "r0" || events[0].RemovedCount != 5 {
		t.Fatalf("unexpected eviction event: %+v", events)
	}

	// 驱逐后同请求只能走回退路由。
	decision, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if decision.MatchedBlocks != 0 {
		t.Fatalf("post-eviction match %d, want 0", decision.MatchedBlocks)
	}
}

func TestLifecycleAcquireStartFinish(t *testing.T) {
	b := newTestBalancer(t, 2)
	blocks := chainFor(20).prefix(3)

	decision, err := b.Acquire(Request{Key: "conv", Blocks: blocks, Tokens: 120})
	if err != nil {
		t.Fatal(err)
	}
	if got := b.replica[decision.ReplicaID].status.QueuedRequests; got != 1 {
		t.Fatalf("queued %d, want 1", got)
	}

	if err := b.Start(decision.ReplicaID, 120); err != nil {
		t.Fatal(err)
	}
	status := b.replica[decision.ReplicaID].status
	if status.QueuedRequests != 0 || status.InFlightTokens != 120 {
		t.Fatalf("after start status wrong: %+v", status)
	}

	if err := b.Finish(decision.ReplicaID, 120, blocks); err != nil {
		t.Fatal(err)
	}
	status = b.replica[decision.ReplicaID].status
	if status.InFlightTokens != 0 {
		t.Fatalf("in-flight tokens %d, want 0", status.InFlightTokens)
	}
	if b.CachedBlockCount(decision.ReplicaID) != 3 {
		t.Fatal("finish did not register cache")
	}
}

func TestSetHealthKeepsPrefixIndex(t *testing.T) {
	b := newTestBalancer(t, 2)
	blocks := chainFor(21).prefix(3)
	if err := b.ReportCache("r0", blocks); err != nil {
		t.Fatal(err)
	}
	if err := b.SetHealth("r0", false); err != nil {
		t.Fatal(err)
	}
	if _, err := b.Route(Request{Key: "k", Blocks: blocks}); err != nil {
		t.Fatal(err)
	}
	// 不健康期间缓存索引保留。
	if b.CachedBlockCount("r0") != 3 {
		t.Fatal("unhealthy replica lost prefix index")
	}
	if err := b.SetHealth("r0", true); err != nil {
		t.Fatal(err)
	}
	decision, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if decision.ReplicaID != "r0" || decision.MatchedBlocks != 3 {
		t.Fatalf("recovered replica not preferred: %+v", decision)
	}
}

func TestCustomCostFuncOverridesDefault(t *testing.T) {
	cfg := DefaultConfig()
	cfg.CostFunc = func(in CostInput) float64 {
		// 纯队列长度代价，完全忽略前缀。
		return in.QueueLoad
	}
	b := New(cfg)
	for i := 0; i < 2; i++ {
		id := replicaName(i)
		_ = b.AddReplica(id, true, 10, 1000)
		_ = b.UpdateStatus(id, ReplicaStatus{TotalMemory: 1000})
	}
	blocks := chainFor(22).prefix(3)
	_ = b.ReportCache("r0", blocks)
	_ = b.UpdateStatus("r0", ReplicaStatus{QueuedRequests: 5, TotalMemory: 100})

	decision, err := b.Route(Request{Key: "k", Blocks: blocks})
	if err != nil {
		t.Fatal(err)
	}
	if decision.ReplicaID != "r1" {
		t.Fatalf("custom cost should pick idle r1, got %s", decision.ReplicaID)
	}
}
