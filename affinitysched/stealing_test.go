package affinitysched

import "testing"

// TestWorkStealingBalancesOverflow verifies threshold-gated tail steals,
// lock protection and memory safety across nodes.
func TestWorkStealingBalancesOverflow(t *testing.T) {
	tasks := make([]Task, 0, 8)
	for i := 0; i < 8; i++ {
		next := Task{
			ID:          "h" + string(rune('0'+i)),
			EstMemory:   20,
			OutputBytes: 0,
			RunDuration: 10_000_000,
			Inputs:      []ShardRef{{ShardID: "hot", Size: 100, Affinity: []string{"n1"}}},
		}
		if i == 7 {
			next.LockedNode = "n1"
		}
		tasks = append(tasks, next)
	}
	nodes := []Node{node("n1", 1000, 0.8), node("n2", 1000, 0.8)}
	cfg := DefaultConfig()
	cfg.StealQueueThreshold = 4
	steals := make([]Event, 0)
	lockedOffNode := false
	cfg.OnEvent = func(e Event) {
		switch e.Kind {
		case EventSteal:
			steals = append(steals, e)
		case EventTaskStarted:
			if e.TaskID == "h7" && e.NodeID != "n1" {
				lockedOffNode = true
			}
		}
	}
	stats := mustRun(t, tasks, nodes, cfg)
	if len(steals) < 2 {
		t.Fatalf("expected repeated steals, got %d", len(steals))
	}
	if lockedOffNode {
		t.Fatalf("locked task was stolen off its pinned node")
	}
	if stats.TasksSpilled != 0 {
		t.Fatalf("unexpected spill: %d", stats.TasksSpilled)
	}
	assertMemorySafe(t, nodes, stats)
	if stats.TasksCompleted != 8 {
		t.Fatalf("completed %d, want 8", stats.TasksCompleted)
	}
	gap := stats.NodeTaskStarts["n1"] - stats.NodeTaskStarts["n2"]
	if gap < 0 {
		gap = -gap
	}
	if gap > 2 {
		t.Fatalf("unexpected post-steal start gap: %d (%v)", gap, stats.NodeTaskStarts)
	}
	// The locked task must remain on n1.
	for _, ev := range steals {
		if ev.TaskID == "h7" {
			t.Fatalf("locked task h7 appeared in a steal event")
		}
	}
}
