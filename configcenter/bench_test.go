package configcenter

import (
	"fmt"
	"testing"
)

func newBenchCenter() *Center {
	c := NewCenter("bench-app")
	_ = c.CreateNamespace("cfg")
	_ = c.PutApp("cfg", "base", "v")
	_ = c.UpsertBranch(&CanaryBranch{
		ID:         "gray",
		Namespaces: map[string]map[string]Entry{"cfg": {"feat": ValueEntry("on")}},
	})
	_ = c.UpsertRule(&Rule{
		ID:       "r",
		Enabled:  true,
		Match:    []Predicate{{Key: "env", Op: OpEq, Value: "canary"}},
		BranchID: "gray",
	})
	return c
}

func BenchmarkResolveMatched(b *testing.B) {
	c := newBenchCenter()
	in := Instance{InstanceID: "bench-1", Env: "canary", Version: "2.3.4"}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		view, err := c.Resolve("cfg", in)
		if err != nil || view.Hash == "" || view.ReleaseID == "" {
			b.Fatalf("视图不完整: %+v err=%v", view, err)
		}
	}
}

func BenchmarkComputeChangesCurrentVector(b *testing.B) {
	c := newBenchCenter()
	in := Instance{InstanceID: "bench-1", Env: "canary"}
	view, err := c.Resolve("cfg", in)
	if err != nil {
		b.Fatal(err)
	}
	vector := map[string]string{"cfg": view.ReleaseID}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		changes := c.ComputeChanges(in, vector)
		if len(changes) != 0 {
			b.Fatalf("当前向量不应有差量，got %+v", changes)
		}
	}
}

// BenchmarkFanOutBroadcast20k 度量一次变更对 2 万挂起等待者做精准
// 差量判定的扇出成本（仅 env=canary 子集视图会变化）。
func BenchmarkFanOutBroadcast20k(b *testing.B) {
	c := newBenchCenter()
	for i := 0; i < 20000; i++ {
		w := &watcher{
			inst:   c.normalize(Instance{InstanceID: fmt.Sprintf("w-%d", i), Env: "prod"}),
			vector: map[string]string{"cfg": "rel-1"},
			ch:     make(chan struct{}, 1),
		}
		c.hub.add(w)
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		c.hub.broadcast(c)
	}
}
