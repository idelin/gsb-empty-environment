package affinitysched

import (
	"testing"
	"time"
)

// TestWaitPolicyFallback verifies that a short affinity window expires and
// the task then runs remotely instead of stalling forever.
func TestWaitPolicyFallback(t *testing.T) {
	tasks := []Task{
		{
			ID:          "a-heavy",
			EstMemory:   10,
			OutputBytes: 0,
			RunDuration: time.Second,
			Inputs: []ShardRef{
				{ShardID: "occupier", Size: 1000, Affinity: []string{"n1"}},
			},
		},
		{
			ID:          "z-waiter",
			EstMemory:   10,
			OutputBytes: 0,
			RunDuration: time.Millisecond,
			Inputs: []ShardRef{
				{ShardID: "only-on-n1", Size: 100, Affinity: []string{"n1"}},
			},
		},
	}
	nodes := []Node{node("n1", 1000, 0.8), node("n2", 1000, 0.8)}
	cfg := DefaultConfig()
	cfg.EnableStealing = false
	cfg.Policy = PolicyWait
	cfg.AffinityWait = 5 * time.Millisecond

	stats := mustRun(t, tasks, nodes, cfg)
	if stats.TasksCompleted != 2 {
		t.Fatalf("completed %d, want 2", stats.TasksCompleted)
	}
	if stats.SoftWaits == 0 {
		t.Fatalf("expected at least one soft-wait deferral")
	}
	if stats.RemoteBytes == 0 {
		t.Fatalf("expected a remote fetch after the wait window expired")
	}
	if stats.Makespan < 100*time.Millisecond {
		t.Fatalf("makespan %s should include the wait window and remote execution", stats.Makespan)
	}
	assertMemorySafe(t, nodes, stats)
}
