package prefixlb

import (
	"sync"
	"testing"
)

func TestConcurrentRoutingAndTopologyChanges(t *testing.T) {
	b := New(DefaultConfig())
	for i := 0; i < 6; i++ {
		id := replicaName(i)
		if err := b.AddReplica(id, true, 16, 4000); err != nil {
			t.Fatal(err)
		}
		if err := b.UpdateStatus(id, ReplicaStatus{TotalMemory: 1000}); err != nil {
			t.Fatal(err)
		}
	}

	chain := newBlockChain(77)
	blocks := chain.prefix(6)

	var wg sync.WaitGroup
	stop := make(chan struct{})

	// 并发路由：混合命中与冷请求。
	for worker := 0; worker < 6; worker++ {
		wg.Add(1)
		go func(seed int) {
			defer wg.Done()
			local := newBlockChain(900 + seed)
			for {
				select {
				case <-stop:
					return
				default:
				}
				req := Request{
					Key:    "k",
					Blocks: local.prefix(3 + seed%3),
					Tokens: 50,
				}
				if _, err := b.Route(req); err != nil {
					t.Error(err)
					return
				}
			}
		}(worker)
	}

	// 并发缓存上报与驱逐。
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 200; i++ {
			id := replicaName(i % 6)
			if i%4 == 0 {
				_, _ = b.ReportEviction(id, blocks[:2], fixedNow)
			} else {
				_ = b.ReportCache(id, blocks)
			}
		}
	}()

	// 并发扩缩容与摘除/恢复。
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 50; i++ {
			id := replicaName(i % 6)
			switch i % 3 {
			case 0:
				_ = b.BeginDrain(id)
			case 1:
				_ = b.EndDrain(id)
			case 2:
				_ = b.SetHealth(id, i%2 == 0)
			}
		}
		for i := 0; i < 6; i++ {
			_ = b.EndDrain(replicaName(i))
			_ = b.SetHealth(replicaName(i), true)
		}
	}()

	// 并发状态上报。
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 200; i++ {
			id := replicaName(i % 6)
			_ = b.UpdateStatus(id, ReplicaStatus{
				QueuedRequests: int64(i % 20),
				InFlightTokens: int64(i * 10 % 4000),
				UsedMemory:     int64(i % 1000),
				TotalMemory:    1000,
			})
		}
	}()

	// 让路由 worker 跑一会儿后统一停止。
	wg.Add(1)
	go func() {
		defer wg.Done()
		for i := 0; i < 300; i++ {
			_ = b.Metrics()
			_ = b.AvailableReplicas()
			_ = b.EvictionEvents()
		}
		close(stop)
	}()

	wg.Wait()

	// 收尾后所有副本恢复可路由，路由必须成功。
	if ids := b.AvailableReplicas(); len(ids) != 6 {
		t.Fatalf("available replicas %v, want 6 healthy replicas", ids)
	}
	if _, err := b.Route(Request{Key: "final", Blocks: blocks}); err != nil {
		t.Fatalf("final route failed: %v", err)
	}
}
