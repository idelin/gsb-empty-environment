package scheduler

import (
	"reflect"
	"testing"
)

func TestDeterministicReplayWithPreemption(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 1000, 1<<30, nil),
		testNode("n2", 1000, 1<<30, nil),
		testNode("n3", 500, 1<<30, nil),
	}
	pods := []Pod{
		testPod("v1", "default", "n1", 1, Labels{"app": "worker"}, Resources{ResourceCPU: 500}),
		testPod("v2", "default", "n1", 2, Labels{"app": "worker"}, Resources{ResourceCPU: 500}),
		testPod("v3", "default", "n2", 1, Labels{"app": "worker"}, Resources{ResourceCPU: 500}),
		testPod("guard", "default", "n3", 1, Labels{"app": "worker"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("critical", "default", "", 10, Labels{"app": "critical"}, Resources{ResourceCPU: 900})

	var reference *ScheduleResult
	for iteration := 0; iteration < 50; iteration++ {
		result, err := NewScheduler().Schedule(snapshot, &target)
		if err != nil {
			t.Fatalf("iteration %d: %v", iteration, err)
		}
		if result.Node != "n2" {
			t.Fatalf("iteration %d: node = %s, want n2", iteration, result.Node)
		}
		if result.Preemption == nil || !reflect.DeepEqual(result.Preemption.VictimKeys(), []string{"default/v3"}) {
			t.Fatalf("iteration %d: victims = %v", iteration, result.Preemption)
		}
		if reference == nil {
			reference = result
			continue
		}
		if result.Node != reference.Node ||
			result.Score != reference.Score ||
			!reflect.DeepEqual(result.Scores, reference.Scores) ||
			!reflect.DeepEqual(result.Preemption.VictimKeys(), reference.Preemption.VictimKeys()) {
			t.Fatalf("iteration %d produced a different decision:\nfirst=%+v\nnow=%+v", iteration, reference, result)
		}
		finalPods := result.Snapshot.Pods()
		if len(finalPods) != len(pods) {
			t.Fatalf("iteration %d: final pod count = %d, want %d", iteration, len(finalPods), len(pods))
		}
		if _, ok := result.Snapshot.Pod("default/v3"); ok {
			t.Fatalf("iteration %d: evicted pod is still present", iteration)
		}
		bound, ok := result.Snapshot.Pod("default/critical")
		if !ok || bound.NodeName != "n2" {
			t.Fatalf("iteration %d: target binding missing or wrong: %+v", iteration, bound)
		}
	}

	if len(snapshot.Pods()) != 4 {
		t.Fatal("replaying Schedule mutated the original snapshot")
	}
	if _, ok := snapshot.Pod("default/v3"); !ok {
		t.Fatal("original snapshot lost a preemption victim")
	}
}

func TestScheduleWithoutPreemptionReturnsBoundSnapshot(t *testing.T) {
	t.Parallel()
	snapshot := NewSnapshot([]Node{
		testNode("n1", 1000, 1<<30, nil),
		testNode("n2", 1000, 1<<30, nil),
	}, nil)
	target := testPod("plain", "default", "", 1, nil, Resources{ResourceCPU: 100})
	result, err := NewScheduler().Schedule(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if result.Node == "" || result.Snapshot == nil {
		t.Fatalf("incomplete result: %+v", result)
	}
	bound, ok := result.Snapshot.Pod("default/plain")
	if !ok || bound.NodeName != result.Node {
		t.Fatalf("target was not bound in the result snapshot: %+v", bound)
	}
	if _, ok := snapshot.Pod("default/plain"); ok {
		t.Fatal("input snapshot was mutated")
	}
}
