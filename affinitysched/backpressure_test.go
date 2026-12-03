package affinitysched

import (
	"testing"
	"time"
)

// TestBackpressureReleaseOrder verifies that a node above its high watermark
// completes the whole DAG without spilling or breaching its hard limit, and
// emits backpressure events while parent dispatch is suspended.
func TestBackpressureReleaseOrder(t *testing.T) {
	tasks := []Task{
		// shallow runs first and retains 200 bytes; src then adds 600 more,
		// tripping the 500-byte high watermark. The deep mid->deepleaf chain
		// must drain the retained intermediates before normal parent flow
		// resumes.
		task("a_shallow", 10, 200, time.Millisecond),
		task("z_src", 10, 600, 2*time.Millisecond),
		task("mid", 10, 100, 2*time.Millisecond, "z_src"),
		task("deepleaf", 10, 0, 2*time.Millisecond, "mid"),
		task("shleaf", 10, 0, 2*time.Millisecond, "a_shallow"),
		task("parent", 10, 50, 2*time.Millisecond),
	}
	nodes := []Node{node("n1", 1000, 0.5)}

	cfg := DefaultConfig()
	cfg.EnableStealing = false
	events := make([]Event, 0)
	cfg.OnEvent = func(e Event) { events = append(events, e) }

	stats := mustRun(t, tasks, nodes, cfg)
	if stats.TasksSpilled != 0 {
		t.Fatalf("DFS release must avoid spill, got %d", stats.TasksSpilled)
	}
	if stats.BackpressureEvents == 0 {
		t.Fatalf("expected high-watermark backpressure events")
	}
	if stats.TasksCompleted != len(tasks) {
		t.Fatalf("completed %d, want %d", stats.TasksCompleted, len(tasks))
	}
	assertMemorySafe(t, nodes, stats)

	// While pressured, only releasers may start: every start immediately
	// following a backpressure event must consume a retained local output.
	for i := 0; i < len(events)-1; i++ {
		if events[i].Kind != EventBackpressure {
			continue
		}
		next := events[i+1]
		if next.Kind != EventTaskStarted {
			t.Fatalf("expected a releaser start after backpressure, got %+v", next)
		}
		if next.TaskID == "parent" {
			t.Fatalf("new parent %q dispatched while node was pressured", next.TaskID)
		}
	}
}

// TestReleaseSelectorOrdering deterministically checks the depth-first vs FIFO
// consumer ordering used while a node is under backpressure.
func TestReleaseSelectorOrdering(t *testing.T) {
	tasks := []Task{
		task("a_shallow", 10, 0, time.Millisecond),
		task("root", 10, 100, time.Millisecond),
		task("z_deep", 10, 100, time.Millisecond, "root"),
		task("deepleaf", 10, 0, time.Millisecond, "z_deep"),
	}
	nodes := []Node{node("n1", 1000, 0.8)}

	dfs, err := NewScheduler(tasks, nodes, DefaultConfig())
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}
	deep := dfs.tasks["z_deep"]
	shallow := dfs.tasks["a_shallow"]
	if !dfs.releaseLess(deep, shallow) {
		t.Fatalf("DFS must prefer the deeper consumer")
	}
	if dfs.releaseLess(shallow, deep) {
		t.Fatalf("DFS must not prefer the shallow consumer under DFS ordering")
	}

	fifoCfg := DefaultConfig()
	fifoCfg.Release = ReleaseFIFO
	fifo, err := NewScheduler(tasks, nodes, fifoCfg)
	if err != nil {
		t.Fatalf("NewScheduler: %v", err)
	}
	fifoDeep := fifo.tasks["z_deep"]
	fifoShallow := fifo.tasks["a_shallow"]
	// FIFO orders purely by readiness sequence and ID, never by depth.
	if got := fifo.releaseLess(fifoDeep, fifoShallow); got {
		t.Fatalf("FIFO must not rank the deeper task first on depth alone")
	}
	if !fifo.releaseLess(fifoShallow, fifoDeep) {
		t.Fatalf("FIFO must keep the earlier-ID shallow task first")
	}
}

// TestSpillLiveness guarantees progress when no ready task fits until a
// retained (still-referenced) intermediate output is evicted to storage.
func TestSpillLiveness(t *testing.T) {
	tasks := []Task{
		task("a_retain", 100, 800, time.Millisecond),
		// b_gate keeps z_leaf from becoming ready while a_retain is
		// resident, so there is no releaser to drain the 800 bytes.
		task("b_gate", 10, 0, 10*time.Millisecond),
		task("c_big", 900, 0, time.Millisecond),
		task("z_leaf", 10, 0, time.Millisecond, "a_retain", "b_gate"),
	}
	nodes := []Node{node("n1", 1000, 0.8)}
	cfg := DefaultConfig()
	stats := mustRun(t, tasks, nodes, cfg)
	if stats.TasksSpilled == 0 {
		t.Fatalf("expected a spill to restore schedulability")
	}
	if stats.TasksCompleted != 4 {
		t.Fatalf("completed %d, want 4", stats.TasksCompleted)
	}
	assertMemorySafe(t, nodes, stats)
}
