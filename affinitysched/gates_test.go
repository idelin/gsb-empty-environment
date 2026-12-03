package affinitysched

import (
	"testing"
	"time"
)

// TestHardGates exercises capability, pinning and memory quota rejection.
func TestHardGates(t *testing.T) {
	tasks := []Task{
		{ID: "gpu-job", EstMemory: 50, RunDuration: time.Millisecond, Capabilities: []string{"gpu"}},
		{ID: "pinned", EstMemory: 10, RunDuration: time.Millisecond, LockedNode: "n1"},
	}
	nodes := []Node{
		node("n1", 100, 0.8, "gpu"),
		node("n2", 100, 0.8),
	}
	s, err := NewScheduler(tasks, nodes, DefaultConfig())
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}
	gpuN1 := s.eligible(s.tasks["gpu-job"], s.nodes["n1"])
	gpuN2 := s.eligible(s.tasks["gpu-job"], s.nodes["n2"])
	if !gpuN1 || gpuN2 {
		t.Fatalf("capability gate wrong: n1=%v n2=%v", gpuN1, gpuN2)
	}
	if s.eligible(s.tasks["pinned"], s.nodes["n2"]) {
		t.Fatalf("locked task must be rejected on a non-pinned node")
	}
	huge := &taskState{spec: &Task{ID: "huge", EstMemory: 110, RunDuration: time.Millisecond}, heapIdx: -1}
	if s.eligible(huge, s.nodes["n1"]) {
		t.Fatalf("oversized task must fail the memory quota gate")
	}

	badTasks := []Task{{ID: "huge", EstMemory: 500, RunDuration: time.Millisecond}}
	if _, err := NewScheduler(badTasks, nodes, DefaultConfig()); err == nil {
		t.Fatalf("expected construction error for a task fitting on no node")
	}
}

// TestValidation rejects cycles and unknown dependencies.
func TestValidation(t *testing.T) {
	nodes := []Node{node("n1", 100, 0.8)}
	cyclic := []Task{
		task("a", 1, 10, time.Millisecond, "b"),
		task("b", 1, 10, time.Millisecond, "a"),
	}
	if _, err := NewScheduler(cyclic, nodes, DefaultConfig()); err == nil {
		t.Fatalf("expected cycle error")
	}
	unknown := []Task{task("a", 1, 10, time.Millisecond, "ghost")}
	if _, err := NewScheduler(unknown, nodes, DefaultConfig()); err == nil {
		t.Fatalf("expected unknown dependency error")
	}
}

// TestDeterministicRun ensures repeated runs produce identical traces.
func TestDeterministicRun(t *testing.T) {
	tasks, nodes := skewTasks(), skewNodes()
	run := func() []Event {
		events := make([]Event, 0)
		cfg := DefaultConfig()
		cfg.OnEvent = func(e Event) { events = append(events, e) }
		mustRun(t, tasks, nodes, cfg)
		return events
	}
	first := run()
	second := run()
	if len(first) != len(second) {
		t.Fatalf("event count differs: %d vs %d", len(first), len(second))
	}
	for i := range first {
		if first[i] != second[i] {
			t.Fatalf("event %d differs: %+v vs %+v", i, first[i], second[i])
		}
	}
}
