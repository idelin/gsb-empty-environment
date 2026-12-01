package scheduler

import (
	"errors"
	"reflect"
	"sort"
	"testing"
)

func TestPDBBlocksPreemption(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 1000, 1<<30, nil),
		testNode("n2", 100, 1<<30, nil),
	}
	pods := []Pod{
		testPod("victim-1", "default", "n1", 1, Labels{"app": "victim"}, Resources{ResourceCPU: 400}),
		testPod("victim-2", "default", "n1", 1, Labels{"app": "victim"}, Resources{ResourceCPU: 400}),
		testPod("victim-3", "default", "n1", 1, Labels{"app": "victim"}, Resources{ResourceCPU: 400}),
		testPod("guard", "default", "n2", 1, Labels{"app": "victim"}, nil),
	}
	budget := PodDisruptionBudget{
		Name:         "strict",
		Namespace:    "default",
		Selector:     LabelSelector{MatchLabels: Labels{"app": "victim"}},
		MinAvailable: 2,
	}
	snapshot := NewSnapshot(nodes, pods, WithPDBs([]PodDisruptionBudget{budget}))
	target := testPod("critical", "default", "", 10, nil, Resources{ResourceCPU: 900})

	_, err := NewScheduler().Schedule(snapshot, &target)
	if !errors.Is(err, ErrNoFeasibleNodes) {
		t.Fatalf("expected ErrNoFeasibleNodes, got %v", err)
	}
	var noFeasible *NoFeasibleNodesError
	if !errors.As(err, &noFeasible) || !errors.Is(noFeasible.PreemptionErr, ErrPreemptionNotPossible) {
		t.Fatalf("expected PDB to make preemption impossible, got %v", err)
	}
	if len(snapshot.Pods()) != 4 {
		t.Fatal("failed preemption mutated the snapshot")
	}

	budget.MinAvailable = 1
	permissive := snapshot.WithPDBs([]PodDisruptionBudget{budget})
	plan, err := NewScheduler().Preempt(permissive, &target)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Node != "n1" || len(plan.Victims) != 3 {
		t.Fatalf("unexpected plan: node=%s victims=%v", plan.Node, plan.VictimKeys())
	}
}

func TestPDBMinAvailablePercent(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 1000, 1<<30, nil),
	}
	pods := []Pod{
		testPod("v1", "default", "n1", 1, Labels{"app": "v"}, Resources{ResourceCPU: 400}),
		testPod("v2", "default", "n1", 1, Labels{"app": "v"}, Resources{ResourceCPU: 400}),
		testPod("guard", "default", "n1", 1, Labels{"app": "v"}, Resources{ResourceCPU: 100}),
	}
	budget := PodDisruptionBudget{
		Namespace:           "default",
		Selector:            LabelSelector{MatchLabels: Labels{"app": "v"}},
		MinAvailablePercent: 66,
	}
	snapshot := NewSnapshot(nodes, pods, WithPDBs([]PodDisruptionBudget{budget}))
	target := testPod("critical", "default", "", 10, nil, Resources{ResourceCPU: 900})

	// 66% of three pods requires two available. Evicting both 400m pods leaves
	// only the guard, so the PDB blocks the only resource-feasible victim set.
	_, err := NewScheduler().Preempt(snapshot, &target)
	if !errors.Is(err, ErrPreemptionNotPossible) {
		t.Fatalf("expected PDB percentage to block preemption, got %v", err)
	}
}

func TestCrossNodeHardAntiAffinityPreemption(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 1000, 1<<30, Labels{"zone": "A"}),
		testNode("n2", 500, 1<<30, Labels{"zone": "A"}),
		testNode("n3", 500, 1<<30, Labels{"zone": "B"}),
	}
	existing := testPod("db", "default", "n2", 1, Labels{"app": "db"}, Resources{ResourceCPU: 500})
	existing.Affinity = &Affinity{
		PodAntiAffinity: &PodAntiAffinity{
			Required: []PodAffinityTerm{{
				LabelSelector: LabelSelector{MatchLabels: Labels{"app": "target"}},
				TopologyKey:   "zone",
			}},
		},
	}
	pods := []Pod{
		testPod("filler", "default", "n1", 1, Labels{"app": "filler"}, Resources{ResourceCPU: 500}),
		existing,
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("target", "default", "", 10, Labels{"app": "target"}, Resources{ResourceCPU: 1000})
	target.Affinity = &Affinity{
		PodAntiAffinity: &PodAntiAffinity{
			Required: []PodAffinityTerm{{
				LabelSelector: LabelSelector{MatchLabels: Labels{"app": "db"}},
				TopologyKey:   "zone",
			}},
		},
	}

	filtered := NewScheduler().Filter(snapshot, &target)
	if len(filtered.Feasible) != 0 {
		t.Fatalf("target should be infeasible before preemption: %v", filtered.Feasible)
	}

	plan, err := NewScheduler().Preempt(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Node != "n1" {
		t.Fatalf("expected n1 plan, got %s", plan.Node)
	}
	wantKeys := []string{"default/db", "default/filler"}
	sort.Strings(wantKeys)
	if !reflect.DeepEqual(plan.VictimKeys(), wantKeys) {
		t.Fatalf("victims = %v, want %v", plan.VictimKeys(), wantKeys)
	}
}

func TestPreemptionCannotBreakExistingHardAffinity(t *testing.T) {
	t.Parallel()
	node := testNode("n1", 1000, 1<<30, nil)
	node.Labels = Labels{"kubernetes.io/hostname": "n1"}
	protected := testPod("app", "default", "n1", 1, Labels{"app": "app"}, Resources{ResourceCPU: 600})
	owner := testPod("owner", "default", "n1", 20, Labels{"app": "owner"}, nil)
	owner.Affinity = &Affinity{
		PodAffinity: &PodAffinity{
			Required: []PodAffinityTerm{{
				LabelSelector: LabelSelector{MatchLabels: Labels{"app": "app"}},
				TopologyKey:   "kubernetes.io/hostname",
			}},
		},
	}
	snapshot := NewSnapshot([]Node{node}, []Pod{protected, owner})
	target := testPod("critical", "default", "", 10, nil, Resources{ResourceCPU: 900})

	_, err := NewScheduler().Preempt(snapshot, &target)
	if !errors.Is(err, ErrPreemptionNotPossible) {
		t.Fatalf("expected hard affinity to prevent eviction, got %v", err)
	}
}

func TestPreemptionChoosesLowestPriorityEqualSizedVictimSet(t *testing.T) {
	t.Parallel()
	nodes := []Node{testNode("n1", 1000, 1<<30, nil)}
	pods := []Pod{
		testPod("alpha", "default", "n1", 9, Labels{"app": "a"}, Resources{ResourceCPU: 300}),
		testPod("bravo", "default", "n1", 1, Labels{"app": "b"}, Resources{ResourceCPU: 300}),
		testPod("charlie", "default", "n1", 5, Labels{"app": "c"}, Resources{ResourceCPU: 300}),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("critical", "default", "", 10, nil, Resources{ResourceCPU: 300})

	plan, err := NewScheduler().Preempt(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(plan.VictimKeys(), []string{"default/bravo"}) {
		t.Fatalf("victims = %v, want lowest-priority bravo", plan.VictimKeys())
	}
}

func TestPreemptionUsesLexicalVictimTieBreak(t *testing.T) {
	t.Parallel()
	nodes := []Node{testNode("n1", 1000, 1<<30, nil)}
	pods := []Pod{
		testPod("zulu", "default", "n1", 1, Labels{"app": "z"}, Resources{ResourceCPU: 300}),
		testPod("alpha", "default", "n1", 1, Labels{"app": "a"}, Resources{ResourceCPU: 300}),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("critical", "default", "", 10, nil, Resources{ResourceCPU: 500})

	plan, err := NewScheduler().Preempt(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(plan.VictimKeys(), []string{"default/alpha"}) {
		t.Fatalf("victims = %v, want lexical alpha", plan.VictimKeys())
	}
}

func TestPreemptionRespectsCrossNodeTopologySpread(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("a", 1000, 1<<30, Labels{"zone": "A"}),
		testNode("b", 1000, 1<<30, Labels{"zone": "B"}),
		testNode("c", 1000, 1<<30, Labels{"zone": "C"}),
	}
	pods := []Pod{
		testPod("web-a1", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-a2", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-a3", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-b1", "default", "b", 1, Labels{"app": "web"}, nil),
		testPod("filler-b", "default", "b", 1, Labels{"app": "other"}, Resources{ResourceCPU: 500}),
		testPod("filler-c", "default", "c", 1, Labels{"app": "other"}, Resources{ResourceCPU: 500}),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web-new", "default", "", 10, Labels{"app": "web"}, Resources{ResourceCPU: 900})
	target.TopologySpreadConstraints = []TopologySpreadConstraint{{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: DoNotSchedule,
		LabelSelector:     LabelSelector{MatchLabels: Labels{"app": "web"}},
	}}

	plan, err := NewScheduler().Preempt(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if plan.Node != "c" {
		t.Fatalf("expected C to be selected, got %s", plan.Node)
	}
	wantKeys := []string{"default/filler-c", "default/web-a1"}
	if !reflect.DeepEqual(plan.VictimKeys(), wantKeys) {
		t.Fatalf("victims = %v, want cross-node topology set %v", plan.VictimKeys(), wantKeys)
	}
}
