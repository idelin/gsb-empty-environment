package affinitysched

import (
	"testing"
	"time"
)

func task(id string, est, out int64, run time.Duration, deps ...string) Task {
	return Task{ID: id, EstMemory: est, OutputBytes: out, RunDuration: run, DependsOn: deps}
}

func node(id string, limit int64, hw float64, caps ...string) Node {
	return Node{ID: id, MemoryLimit: limit, HighWatermark: hw, Capabilities: caps}
}

func assertNoErr(t *testing.T, stats Stats, err error) Stats {
	t.Helper()
	if err != nil {
		t.Fatalf("unexpected scheduler error: %v", err)
	}
	if stats.TasksCompleted == 0 {
		t.Fatalf("no tasks completed")
	}
	return stats
}

func mustRun(t *testing.T, tasks []Task, nodes []Node, cfg Config) Stats {
	t.Helper()
	s, err := NewScheduler(tasks, nodes, cfg)
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}
	stats, err := s.Run()
	return assertNoErr(t, stats, err)
}

func assertMemorySafe(t *testing.T, nodes []Node, stats Stats) {
	t.Helper()
	for _, n := range nodes {
		if got := stats.MaxResident[n.ID]; got > n.MemoryLimit {
			t.Fatalf("node %s resident %d exceeds hard limit %d", n.ID, got, n.MemoryLimit)
		}
	}
}

func indexOf(xs []string, want string) int {
	for i, x := range xs {
		if x == want {
			return i
		}
	}
	return -1
}

// TestPriorityAndCost verifies dependency/input-weighted priority and
// per-node expected transfer cost including upstream intermediates.
func TestPriorityAndCost(t *testing.T) {
	tasks := []Task{
		{ID: "a", EstMemory: 1, RunDuration: time.Millisecond, OutputBytes: 100},
		{ID: "b", EstMemory: 1, RunDuration: time.Millisecond,
			Inputs:      []ShardRef{{ShardID: "s1", Size: 40, Affinity: []string{"n1"}}},
			DependsOn:   []string{"a"},
			OutputBytes: 10},
		{ID: "c", EstMemory: 1, RunDuration: time.Millisecond,
			Inputs:      []ShardRef{{ShardID: "s2", Size: 100, Affinity: []string{"n2"}}},
			DependsOn:   []string{"a"},
			OutputBytes: 10},
	}
	nodes := []Node{node("n1", 1000, 0.8), node("n2", 1000, 0.8)}
	cfg := DefaultConfig()
	s, err := NewScheduler(tasks, nodes, cfg)
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}

	scoreB, _ := s.ReadyScore("b")
	scoreC, _ := s.ReadyScore("c")
	if scoreC <= scoreB {
		t.Fatalf("heavier input task c (%d) must outrank b (%d)", scoreC, scoreB)
	}

	stats := mustRun(t, tasks, nodes, cfg)
	if stats.TasksCompleted != 3 {
		t.Fatalf("completed %d, want 3", stats.TasksCompleted)
	}

	s2, _ := NewScheduler(tasks, nodes, cfg)
	// On a fresh DAG the upstream output has not been produced yet, so its
	// full retained size is charged everywhere; the shard locality hint alone
	// differentiates n1 from n2.
	costN1, _ := s2.ExpectedTransferCost("b", "n1")
	costN2, _ := s2.ExpectedTransferCost("b", "n2")
	if costN1 != 100 {
		t.Fatalf("local shard cost on n1 = %d, want only upstream 100", costN1)
	}
	if costN2 != 40+100 {
		t.Fatalf("remote shard + upstream output cost = %d, want %d", costN2, 40+100)
	}
}
