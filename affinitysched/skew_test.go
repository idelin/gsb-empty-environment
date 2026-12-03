package affinitysched

import (
	"testing"
	"time"
)

func skewTasks() []Task {
	tasks := make([]Task, 0, 10)
	for i := 0; i < 9; i++ {
		tasks = append(tasks, Task{
			ID:          "hot-" + string(rune('a'+i)),
			EstMemory:   10,
			OutputBytes: 0,
			RunDuration: 20 * time.Millisecond,
			Inputs:      []ShardRef{{ShardID: "hot-shard", Size: 500, Affinity: []string{"n1"}}},
		})
	}
	tasks = append(tasks, Task{
		ID:          "cold",
		EstMemory:   10,
		OutputBytes: 0,
		RunDuration: 10 * time.Millisecond,
		Inputs:      []ShardRef{{ShardID: "cold-shard", Size: 50, Affinity: []string{"n2"}}},
	})
	return tasks
}

func skewNodes() []Node {
	return []Node{node("n1", 1000, 0.8), node("n2", 1000, 0.8)}
}

// TestHotShardSkew verifies affinity preserves locality while stealing and the
// wait policy change throughput under a strongly skewed hot shard.
func TestHotShardSkew(t *testing.T) {
	base := DefaultConfig()
	base.StealQueueThreshold = 3

	statsSteal := mustRun(t, skewTasks(), skewNodes(), base)
	if statsSteal.TasksSpilled != 0 {
		t.Fatalf("unexpected spills: %d", statsSteal.TasksSpilled)
	}
	if statsSteal.Steals == 0 {
		t.Fatalf("expected work stealing under hot-shard skew")
	}
	assertMemorySafe(t, skewNodes(), statsSteal)
	balanced := statsSteal.NodeTaskStarts["n1"] - statsSteal.NodeTaskStarts["n2"]
	if balanced < 0 {
		balanced = -balanced
	}
	if balanced > 4 {
		t.Fatalf("load imbalance %d too large after stealing", balanced)
	}

	noSteal := base
	noSteal.EnableStealing = false
	statsLocal := mustRun(t, skewTasks(), skewNodes(), noSteal)
	if statsLocal.RemoteBytes > statsSteal.RemoteBytes {
		t.Fatalf("no-steal run transferred %d, stealing run %d; locality-only should fetch no more bytes",
			statsLocal.RemoteBytes, statsSteal.RemoteBytes)
	}

	waitCfg := base
	waitCfg.EnableStealing = false
	waitCfg.Policy = PolicyWait
	waitCfg.AffinityWait = time.Hour
	statsWait := mustRun(t, skewTasks(), skewNodes(), waitCfg)
	if statsWait.SoftWaits == 0 {
		t.Fatalf("PolicyWait should record soft-wait deferrals")
	}
	if statsWait.RemoteBytes > statsSteal.RemoteBytes {
		t.Fatalf("wait policy fetched %d remote bytes, stealing fetched %d",
			statsWait.RemoteBytes, statsSteal.RemoteBytes)
	}
	if statsWait.Makespan <= statsSteal.Makespan {
		t.Fatalf("affinity waiting makespan %s should be slower than stolen balance %s",
			statsWait.Makespan, statsSteal.Makespan)
	}
}
