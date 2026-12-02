package scheduler_test

import (
	"context"
	"errors"
	"fmt"
	"strings"
	"testing"
	"time"

	"prescreen.local/ps-1ff91d5e72/scheduler"
)

func seconds(value int64) time.Duration {
	return time.Duration(value) * time.Second
}

func resources(cpu, memory, gpu int64) scheduler.Resources {
	return scheduler.Resources{CPU: cpu, Memory: memory, GPU: gpu}
}

func runScheduler(t *testing.T, dag scheduler.DAG, cfg scheduler.Config) (*scheduler.Scheduler, *scheduler.Report) {
	t.Helper()
	schedulerInstance, err := scheduler.New(dag, cfg)
	if err != nil {
		t.Fatalf("New() returned error: %v", err)
	}
	report, err := schedulerInstance.Run(context.Background())
	if err != nil {
		t.Fatalf("Run() returned error: %v", err)
	}
	return schedulerInstance, report
}

func requireStatus(t *testing.T, report *scheduler.Report, id string, want scheduler.Status) scheduler.NodeReport {
	t.Helper()
	got, ok := report.Nodes[id]
	if !ok {
		t.Fatalf("node %q missing from report", id)
	}
	if got.Status != want {
		t.Fatalf("node %q status = %q, want %q (reason=%s)", id, got.Status, want, got.Reason)
	}
	return got
}

func requireZeroLeak(t *testing.T, schedulerInstance *scheduler.Scheduler, report *scheduler.Report) {
	t.Helper()
	if used := schedulerInstance.UsedResources(); !used.IsZero() {
		t.Fatalf("resources still in use after Run: %s", used)
	}
	if report.Account.Current != schedulerInstance.UsedResources() {
		t.Fatalf("account current %s does not match scheduler used %s", report.Account.Current, schedulerInstance.UsedResources())
	}
	if report.Account.Acquired != report.Account.Released {
		t.Fatalf("resource leak: acquired=%s released=%s", report.Account.Acquired, report.Account.Released)
	}
}

func TestCPMCriticalPathAndCycleValidation(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "A", Duration: seconds(2)},
			{ID: "B", Duration: seconds(3), Requirements: resources(1, 0, 0)},
			{ID: "C", Duration: seconds(1)},
			{ID: "D", Duration: seconds(2)},
		},
		Edges: []scheduler.Edge{
			{From: "A", To: "B"},
			{From: "A", To: "C"},
			{From: "B", To: "D"},
			{From: "C", To: "D"},
		},
	}

	analysis, err := scheduler.Analyze(dag)
	if err != nil {
		t.Fatalf("Analyze() error: %v", err)
	}
	if analysis.Duration != seconds(7) {
		t.Fatalf("project duration = %s, want 7s", analysis.Duration)
	}

	want := map[string]struct {
		es, ls, slack time.Duration
		critical      bool
	}{
		"A": {0, 0, 0, true},
		"B": {seconds(2), seconds(2), 0, true},
		"C": {seconds(2), seconds(4), seconds(2), false},
		"D": {seconds(5), seconds(5), 0, true},
	}
	for id, expected := range want {
		timing := analysis.Timing[id]
		if timing.EarliestStart != expected.es || timing.LatestStart != expected.ls || timing.Slack != expected.slack {
			t.Errorf("node %s timing = ES %s LS %s slack %s; want ES %s LS %s slack %s",
				id, timing.EarliestStart, timing.LatestStart, timing.Slack, expected.es, expected.ls, expected.slack)
		}
		if timing.Critical != expected.critical {
			t.Errorf("node %s critical = %v, want %v", id, timing.Critical, expected.critical)
		}
	}

	if path := strings.Join(analysis.CriticalPath, ","); path != "A,B,D" {
		t.Fatalf("critical path = %q, want A,B,D", path)
	}

	cyclic := scheduler.DAG{
		Nodes: []scheduler.Node{{ID: "a", Duration: time.Second}, {ID: "b", Duration: time.Second}},
		Edges: []scheduler.Edge{{From: "a", To: "b"}, {From: "b", To: "a"}},
	}
	if _, err := scheduler.Analyze(cyclic); !errors.Is(err, scheduler.ErrCycle) {
		t.Fatalf("cycle error = %v, want scheduler.ErrCycle", err)
	}
}

func TestMultiResourceBottleneckProducesOptimalTimeline(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "root", Duration: seconds(1)},
			{ID: "gpu-critical-1", Duration: seconds(4), Requirements: resources(1, 2, 2)},
			{ID: "gpu-critical-2", Duration: seconds(3), Requirements: resources(1, 2, 2)},
			{ID: "cpu-memory-branch", Duration: seconds(5), Requirements: resources(4, 8, 0)},
		},
		Edges: []scheduler.Edge{
			{From: "root", To: "gpu-critical-1"},
			{From: "gpu-critical-1", To: "gpu-critical-2"},
			{From: "root", To: "cpu-memory-branch"},
		},
	}
	cfg := scheduler.Config{
		Capacity:            resources(4, 8, 2),
		Policy:              scheduler.PolicyContinueOnUnrelated,
		StarvationThreshold: seconds(10),
	}
	schedulerInstance, report := runScheduler(t, dag, cfg)

	wantTimeline := map[string][2]time.Duration{
		"root":              {0, seconds(1)},
		"gpu-critical-1":    {seconds(1), seconds(5)},
		"gpu-critical-2":    {seconds(5), seconds(8)},
		"cpu-memory-branch": {seconds(8), seconds(13)},
	}
	for id, interval := range wantTimeline {
		node := requireStatus(t, report, id, scheduler.StatusSucceeded)
		if node.Start != interval[0] || node.End != interval[1] {
			t.Errorf("node %s interval = [%s,%s], want [%s,%s]", id, node.Start, node.End, interval[0], interval[1])
		}
	}

	if report.Makespan != seconds(13) {
		t.Fatalf("makespan = %s, want optimal resource-constrained 13s", report.Makespan)
	}
	if path := strings.Join(report.CriticalPath, ","); path != "root,gpu-critical-1,gpu-critical-2" {
		t.Fatalf("CPM path = %q", path)
	}
	if report.PeakUsage != cfg.Capacity {
		t.Errorf("peak usage = %s, want capacity %s", report.PeakUsage, cfg.Capacity)
	}
	requireZeroLeak(t, schedulerInstance, report)
}

func TestLargeTaskAntiStarvationReservation(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "gate", Duration: seconds(1)},
			{ID: "hog", Duration: seconds(5), Requirements: resources(2, 16, 6)},
			{ID: "filler-0", Duration: seconds(1), Requirements: resources(1, 8, 2)},
			{ID: "large-critical", Duration: seconds(10), Requirements: resources(8, 64, 8)},
			{ID: "small-1", Duration: seconds(1), Requirements: resources(1, 8, 2)},
			{ID: "small-2", Duration: seconds(1), Requirements: resources(1, 8, 2)},
			{ID: "small-3", Duration: seconds(1), Requirements: resources(1, 8, 2)},
			{ID: "small-4", Duration: seconds(1), Requirements: resources(1, 8, 2)},
		},
		Edges: []scheduler.Edge{
			{From: "gate", To: "large-critical"},
			{From: "gate", To: "small-1"},
			{From: "gate", To: "small-2"},
			{From: "gate", To: "small-3"},
			{From: "gate", To: "small-4"},
		},
	}
	cfg := scheduler.Config{
		Capacity:            resources(8, 64, 8),
		Policy:              scheduler.PolicyContinueOnUnrelated,
		StarvationThreshold: time.Second,
	}
	schedulerInstance, report := runScheduler(t, dag, cfg)

	wantTimeline := map[string][2]time.Duration{
		"gate":           {0, seconds(1)},
		"hog":            {0, seconds(5)},
		"filler-0":       {0, seconds(1)},
		"small-1":        {seconds(1), seconds(2)},
		"small-2":        {seconds(2), seconds(3)},
		"small-3":        {seconds(3), seconds(4)},
		"small-4":        {seconds(4), seconds(5)},
		"large-critical": {seconds(5), seconds(15)},
	}
	for id, interval := range wantTimeline {
		node := requireStatus(t, report, id, scheduler.StatusSucceeded)
		if node.Start != interval[0] || node.End != interval[1] {
			t.Errorf("node %s interval = [%s,%s], want [%s,%s]", id, node.Start, node.End, interval[0], interval[1])
		}
	}

	if report.Makespan != seconds(15) {
		t.Fatalf("makespan = %s, want GPU-work lower bound 15s", report.Makespan)
	}
	if report.PeakUsage != cfg.Capacity {
		t.Errorf("peak usage = %s, want saturated capacity %s", report.PeakUsage, cfg.Capacity)
	}

	if len(report.Reservations) != 1 {
		t.Fatalf("reservations = %+v, want one guard for large-critical", report.Reservations)
	}
	guard := report.Reservations[0]
	if guard.NodeID != "large-critical" || guard.EarliestStart != seconds(5) {
		t.Fatalf("unexpected guard: %+v", guard)
	}
	if !guard.Starved {
		t.Fatalf("large task guard was not marked starved after waiting: %+v", guard)
	}
	requireZeroLeak(t, schedulerInstance, report)
}

func TestReservationDefersTaskThatWouldCrossGuardedSlot(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "gate", Duration: seconds(1)},
			{ID: "hog", Duration: seconds(5), Requirements: resources(0, 0, 6)},
			{ID: "large", Duration: seconds(10), Requirements: resources(0, 0, 8)},
			{ID: "short-safe", Duration: seconds(4), Requirements: resources(0, 0, 2)},
			{ID: "long-crosser", Duration: seconds(6), Requirements: resources(0, 0, 2)},
		},
		Edges: []scheduler.Edge{
			{From: "gate", To: "large"},
			{From: "gate", To: "short-safe"},
			{From: "gate", To: "long-crosser"},
		},
	}
	cfg := scheduler.Config{Capacity: resources(0, 0, 8), StarvationThreshold: time.Hour}
	schedulerInstance, report := runScheduler(t, dag, cfg)

	requireStatus(t, report, "hog", scheduler.StatusSucceeded)
	requireStatus(t, report, "short-safe", scheduler.StatusSucceeded)
	large := requireStatus(t, report, "large", scheduler.StatusSucceeded)
	crosser := requireStatus(t, report, "long-crosser", scheduler.StatusSucceeded)

	if large.Start != seconds(5) || large.End != seconds(15) {
		t.Errorf("large interval = [%s,%s], want [5s,15s]", large.Start, large.End)
	}
	if short := report.Nodes["short-safe"]; short.Start != seconds(1) || short.End != seconds(5) {
		t.Errorf("short-safe interval = [%s,%s], want [1s,5s]", short.Start, short.End)
	}
	if crosser.Start != seconds(15) || crosser.End != seconds(21) {
		t.Errorf("crosser interval = [%s,%s], want [15s,21s] (deferred from guarded slot)", crosser.Start, crosser.End)
	}
	requireZeroLeak(t, schedulerInstance, report)
}

func TestLocalFailureTransitiveSkipAndResourceRelease(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "root", Duration: seconds(1), Requirements: resources(1, 2, 0)},
			{ID: "fail", Duration: seconds(2), Requirements: resources(2, 4, 1)},
			{ID: "down-1", Duration: seconds(1), Requirements: resources(1, 2, 1)},
			{ID: "down-2", Duration: seconds(1), Requirements: resources(1, 2, 1)},
			{ID: "unrelated", Duration: seconds(4), Requirements: resources(2, 8, 1)},
		},
		Edges: []scheduler.Edge{
			{From: "root", To: "fail"},
			{From: "fail", To: "down-1"},
			{From: "down-1", To: "down-2"},
		},
	}
	cfg := scheduler.Config{
		Capacity:            resources(4, 16, 2),
		Policy:              scheduler.PolicyContinueOnUnrelated,
		StarvationThreshold: time.Hour,
		Failure: func(node scheduler.Node) error {
			if node.ID == "fail" {
				return errors.New("injected node failure")
			}
			return nil
		},
	}
	schedulerInstance, report := runScheduler(t, dag, cfg)

	if report.Status != scheduler.RunFailed {
		t.Fatalf("report status = %q, want FAILED", report.Status)
	}
	failed := requireStatus(t, report, "fail", scheduler.StatusFailed)
	if failed.Reason != "injected node failure" {
		t.Errorf("failure reason = %q", failed.Reason)
	}
	requireStatus(t, report, "down-1", scheduler.StatusSkipped)
	requireStatus(t, report, "down-2", scheduler.StatusSkipped)
	unrelated := requireStatus(t, report, "unrelated", scheduler.StatusSucceeded)
	if unrelated.Start != 0 || unrelated.End != seconds(4) {
		t.Errorf("unrelated interval = [%s,%s], want [0,4s]", unrelated.Start, unrelated.End)
	}

	skipped := strings.Join(report.SkippedNodes, ",")
	if !strings.Contains(skipped, "down-1") || !strings.Contains(skipped, "down-2") {
		t.Errorf("skipped nodes = %v, want transitive downstream closure", report.SkippedNodes)
	}
	for _, id := range report.SkippedNodes {
		if allocation := report.Nodes[id].Allocation; !allocation.IsZero() {
			t.Errorf("skipped node %s held allocation %s", id, allocation)
		}
	}
	requireZeroLeak(t, schedulerInstance, report)
}

func TestFailurePoliciesPropagateDifferentClosures(t *testing.T) {
	buildDAG := func() scheduler.DAG {
		return scheduler.DAG{
			Nodes: []scheduler.Node{
				{ID: "a", Duration: seconds(1)},
				{ID: "b", Duration: seconds(1), Requirements: resources(0, 0, 1)},
				{ID: "d", Duration: seconds(1), Requirements: resources(0, 0, 1)},
				{ID: "c", Duration: seconds(1), Requirements: resources(0, 0, 1)},
				{ID: "e", Duration: seconds(1), Requirements: resources(0, 0, 1)},
			},
			Edges: []scheduler.Edge{
				{From: "a", To: "b"},
				{From: "b", To: "d"},
			},
		}
	}
	cfg := scheduler.Config{
		Capacity:            resources(0, 0, 1),
		StarvationThreshold: time.Hour,
		Failure: func(node scheduler.Node) error {
			if node.ID == "b" {
				return errors.New("boom")
			}
			return nil
		},
	}

	t.Run("continue-on-unrelated", func(t *testing.T) {
		testCfg := cfg
		testCfg.Policy = scheduler.PolicyContinueOnUnrelated
		schedulerInstance, report := runScheduler(t, buildDAG(), testCfg)

		requireStatus(t, report, "b", scheduler.StatusFailed)
		requireStatus(t, report, "d", scheduler.StatusSkipped)
		e := requireStatus(t, report, "e", scheduler.StatusSucceeded)
		if e.Start != seconds(2) || e.End != seconds(3) {
			t.Errorf("unrelated blocked node e interval = [%s,%s], want [2s,3s]", e.Start, e.End)
		}
		if strings.Contains(strings.Join(report.SkippedNodes, ","), "e") {
			t.Errorf("unrelated node e was skipped under continue-on-unrelated: %v", report.SkippedNodes)
		}
		requireZeroLeak(t, schedulerInstance, report)
	})

	t.Run("fail-fast", func(t *testing.T) {
		testCfg := cfg
		testCfg.Policy = scheduler.PolicyFailFast
		schedulerInstance, report := runScheduler(t, buildDAG(), testCfg)

		requireStatus(t, report, "b", scheduler.StatusFailed)
		requireStatus(t, report, "d", scheduler.StatusSkipped)
		e := requireStatus(t, report, "e", scheduler.StatusSkipped)
		if e.Reason == "" {
			t.Error("fail-fast skipped node e has no propagation reason")
		}
		if !containsID(report.SkippedNodes, "e") || !containsID(report.SkippedNodes, "d") {
			t.Errorf("skipped nodes = %v, want d and unrelated e", report.SkippedNodes)
		}
		requireZeroLeak(t, schedulerInstance, report)
	})
}

func TestHundredsNodeDAGCompletesWithoutLeak(t *testing.T) {
	const layers = 20
	const width = 15

	dag := scheduler.DAG{}
	for layer := 0; layer < layers; layer++ {
		for index := 0; index < width; index++ {
			dag.Nodes = append(dag.Nodes, scheduler.Node{
				ID:           fmt.Sprintf("node-%02d-%02d", layer, index),
				Duration:     time.Millisecond * time.Duration(1+(layer%3)),
				Requirements: resources(1, 1, int64(index%2)),
			})
		}
	}
	for layer := 0; layer+1 < layers; layer++ {
		for left := 0; left < width; left++ {
			for right := 0; right < width; right++ {
				dag.Edges = append(dag.Edges, scheduler.Edge{
					From: fmt.Sprintf("node-%02d-%02d", layer, left),
					To:   fmt.Sprintf("node-%02d-%02d", layer+1, right),
				})
			}
		}
	}

	cfg := scheduler.Config{
		Capacity:            resources(16, 256, 8),
		Policy:              scheduler.PolicyContinueOnUnrelated,
		StarvationThreshold: time.Hour,
	}
	schedulerInstance, report := runScheduler(t, dag, cfg)

	if report.Status != scheduler.RunCompleted {
		t.Fatalf("status = %q, want COMPLETED", report.Status)
	}
	if len(report.Nodes) != layers*width {
		t.Fatalf("node reports = %d, want %d", len(report.Nodes), layers*width)
	}
	for id, node := range report.Nodes {
		if node.Status != scheduler.StatusSucceeded {
			t.Fatalf("node %s status = %q reason=%s", id, node.Status, node.Reason)
		}
	}
	if len(report.CriticalPath) != layers {
		t.Fatalf("critical path length = %d, want %d", len(report.CriticalPath), layers)
	}
	requireZeroLeak(t, schedulerInstance, report)
}

func TestNewRejectsNodeAboveCapacity(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{{ID: "too-big", Duration: time.Second, Requirements: resources(9, 0, 0)}},
	}
	_, err := scheduler.New(dag, scheduler.Config{Capacity: resources(8, 0, 0)})
	if !errors.Is(err, scheduler.ErrInvalidConfig) {
		t.Fatalf("New() error = %v, want scheduler.ErrInvalidConfig", err)
	}
}

func TestScheduleConvenienceAndDispatchHook(t *testing.T) {
	dag := scheduler.DAG{
		Nodes: []scheduler.Node{
			{ID: "a", Duration: seconds(1), Requirements: resources(1, 0, 1)},
			{ID: "b", Duration: seconds(1), Requirements: resources(0, 0, 1)},
			{ID: "c", Duration: seconds(1), Requirements: resources(1, 0, 0)},
		},
		Edges: []scheduler.Edge{{From: "a", To: "b"}},
	}

	var hookOrder []string
	report, err := scheduler.Schedule(context.Background(), dag, scheduler.Config{
		Capacity: resources(2, 0, 1),
		DispatchHook: func(record scheduler.DispatchRecord) {
			hookOrder = append(hookOrder, record.NodeID)
		},
	})
	if err != nil {
		t.Fatalf("Schedule() error: %v", err)
	}
	if report.Status != scheduler.RunCompleted {
		t.Fatalf("status = %q, want COMPLETED", report.Status)
	}
	if got, want := strings.Join(hookOrder, ","), "a,c,b"; got != want {
		t.Fatalf("dispatch hook order = %q, want %q", got, want)
	}
	if got, want := strings.Join(report.DispatchOrder, ","), "a,c,b"; got != want {
		t.Fatalf("dispatch order = %q, want %q", got, want)
	}
}

func containsID(ids []string, want string) bool {
	for _, id := range ids {
		if id == want {
			return true
		}
	}
	return false
}
