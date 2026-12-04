package preemption_test

import (
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-adc04f3af4/preemption"
)

func testPod(uid string, priority int32, cpuMillis int64, options ...func(*preemption.Pod)) *preemption.Pod {
	pod := &preemption.Pod{
		UID:       uid,
		Name:      uid,
		Priority:  priority,
		CreatedAt: time.Date(2026, time.January, 1, 0, 0, 0, 0, time.UTC),
		Requests:  preemption.CPUResources(cpuMillis),
	}
	for _, option := range options {
		option(pod)
	}
	return pod
}

func withMemory(bytes int64) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		if pod.Requests == nil {
			pod.Requests = preemption.ResourceList{}
		}
		pod.Requests[preemption.ResourceMemory] = bytes
	}
}

func withExtendedResource(name string, amount int64) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		if pod.Requests == nil {
			pod.Requests = preemption.ResourceList{}
		}
		pod.Requests[name] = amount
	}
}

func withLabels(labels map[string]string) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		pod.Labels = labels
	}
}

func withCreatedAt(createdAt time.Time) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		pod.CreatedAt = createdAt
	}
}

func withPreemptionPolicy(policy preemption.PreemptionPolicy) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		pod.PreemptionPolicy = policy
	}
}

func withNominatedNodeName(nodeName string) func(*preemption.Pod) {
	return func(pod *preemption.Pod) {
		pod.NominatedNodeName = nodeName
	}
}

func testNode(name string, cpuMillis int64, pods ...*preemption.Pod) *preemption.Node {
	return &preemption.Node{
		Name:     name,
		Capacity: preemption.CPUResources(cpuMillis),
		Pods:     pods,
	}
}

func assertUIDs(t *testing.T, got []string, want ...string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("UID count = %d (%v), want %d (%v)", len(got), got, len(want), want)
	}
	for index := range want {
		if got[index] != want[index] {
			t.Fatalf("UID[%d] = %q, want %q; full list=%v", index, got[index], want[index], got)
		}
	}
}

func assertUIDSet(t *testing.T, got []string, want ...string) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("UID count = %d (%v), want %d (%v)", len(got), got, len(want), want)
	}
	gotSet := make(map[string]bool, len(got))
	for _, uid := range got {
		gotSet[uid] = true
	}
	for _, uid := range want {
		if !gotSet[uid] {
			t.Fatalf("missing UID %q in %v", uid, got)
		}
	}
}

func TestPreemptionPolicyNeverBlocksDecision(t *testing.T) {
	preemptor := testPod("never-preemptor", 100, 80,
		withPreemptionPolicy(preemption.PolicyNever),
	)
	node := testNode("node-1", 100, testPod("low-victim", 10, 90))

	if preemption.EligibleToPreempt(preemptor) {
		t.Fatal("PreemptionPolicy=Never must not be eligible")
	}
	if preemption.EligibleToPreempt(testPod("default-preemptor", 100, 1)) == false {
		t.Fatal("empty preemption policy must default to PreemptLowerPriority")
	}

	_, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{node},
	})
	if !errors.Is(err, preemption.ErrPreemptionPolicyNever) {
		t.Fatalf("Decide error = %v, want ErrPreemptionPolicyNever", err)
	}
}

func TestStrictLowerPriorityAndNeverVictimAllowed(t *testing.T) {
	preemptor := testPod("preemptor", 100, 100)
	equalPriority := testPod("equal-priority", 100, 900)
	higherPriority := testPod("higher-priority", 200, 0)
	neverVictim := testPod("never-policy-victim", 10, 95,
		withPreemptionPolicy(preemption.PolicyNever),
	)
	node := testNode("strict-node", 1000, equalPriority, higherPriority, neverVictim)

	if err := preemption.CheckVictimPriority(preemptor, equalPriority); !errors.Is(err, preemption.ErrVictimPriorityNotLower) {
		t.Fatalf("equal priority victim error = %v, want ErrVictimPriorityNotLower", err)
	}
	if err := preemption.CheckVictimPriority(preemptor, higherPriority); !errors.Is(err, preemption.ErrVictimPriorityNotLower) {
		t.Fatalf("higher priority victim error = %v, want ErrVictimPriorityNotLower", err)
	}
	if err := preemption.CheckVictimPriority(preemptor, neverVictim); err != nil {
		t.Fatalf("strictly lower victim should be valid: %v", err)
	}

	result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
	if err != nil {
		t.Fatalf("SolveNode returned error: %v", err)
	}
	if !result.Feasible {
		t.Fatalf("node should be feasible after removing lower-priority pods: %s", result.Reason)
	}
	assertUIDs(t, result.VictimUIDs, "never-policy-victim")

	plan, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{node},
	})
	if err != nil {
		t.Fatalf("Decide returned error: %v", err)
	}
	assertUIDs(t, plan.VictimUIDs, "never-policy-victim")
	if plan.NominatedNodeName != "strict-node" || plan.NodeName != "strict-node" {
		t.Fatalf("plan nomination = %q on node %q", plan.NominatedNodeName, plan.NodeName)
	}
}

func TestReprieveReturnsUnnecessaryVictims(t *testing.T) {
	preemptor := testPod("preemptor", 100, 60)
	higherVictim := testPod("higher-priority-victim", 90, 30)
	lowerVictim := testPod("lower-priority-victim", 10, 20)
	node := testNode("reprieve-node", 100, higherVictim, lowerVictim)

	result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
	if err != nil {
		t.Fatalf("SolveNode returned error: %v", err)
	}
	if !result.Feasible {
		t.Fatalf("expected feasible node: %s", result.Reason)
	}
	assertUIDs(t, result.VictimUIDs, "lower-priority-victim")

	allReturnedNode := testNode("all-returned", 100,
		testPod("small-high", 90, 20),
		testPod("small-low", 10, 30),
	)
	allReturnedResult, err := preemption.SolveNode(allReturnedNode, testPod("small-pre", 100, 40), nil, allReturnedNode.Pods)
	if err != nil {
		t.Fatalf("SolveNode all-returned error: %v", err)
	}
	if len(allReturnedResult.Victims) != 0 {
		t.Fatalf("all nonessential victims should be reprieved, got %v", allReturnedResult.VictimUIDs)
	}

	_, err = preemption.Decide(preemption.Request{
		Preemptor: testPod("already-fits-pre", 100, 40),
		Nodes:     []*preemption.Node{allReturnedNode},
	})
	if !errors.Is(err, preemption.ErrNoCandidate) {
		t.Fatalf("zero-victim node should not be a preemption candidate, got %v", err)
	}
}

func TestPDBZeroBudgetAvoidsViolationByReprievingProtectedPod(t *testing.T) {
	preemptor := testPod("preemptor", 100, 50)
	protected := testPod("pdb-protected", 10, 40, withLabels(map[string]string{"app": "web"}))
	ordinary := testPod("ordinary-victim", 90, 20, withLabels(map[string]string{"app": "worker"}))
	node := testNode("pdb-avoid-node", 100, protected, ordinary)
	pdb := preemption.NewPDB("web-zero-budget", map[string]string{"app": "web"}, 0)

	plan, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{node},
		PDBs:      []*preemption.PDB{pdb},
	})
	if err != nil {
		t.Fatalf("Decide returned error: %v", err)
	}
	assertUIDs(t, plan.VictimUIDs, "ordinary-victim")
	if plan.NumPDBViolations != 0 {
		t.Fatalf("NumPDBViolations = %d, want 0", plan.NumPDBViolations)
	}
}

func TestPDBZeroBudgetForcesMinimumViolation(t *testing.T) {
	t.Run("single unavoidable protected victim", func(t *testing.T) {
		preemptor := testPod("preemptor", 100, 80)
		protected := testPod("only-protected", 10, 30, withLabels(map[string]string{"app": "web"}))
		node := testNode("forced-single", 100, protected)
		pdb := preemption.NewPDB("web-zero-budget", map[string]string{"app": "web"}, 0)

		plan, err := preemption.Decide(preemption.Request{
			Preemptor: preemptor,
			Nodes:     []*preemption.Node{node},
			PDBs:      []*preemption.PDB{pdb},
		})
		if err != nil {
			t.Fatalf("Decide returned error: %v", err)
		}
		assertUIDs(t, plan.VictimUIDs, "only-protected")
		if plan.NumPDBViolations != 1 {
			t.Fatalf("NumPDBViolations = %d, want 1", plan.NumPDBViolations)
		}
	})

	t.Run("reprieve one protected victim and violate exactly one PDB", func(t *testing.T) {
		preemptor := testPod("preemptor", 100, 50)
		protectedHigh := testPod("protected-high", 20, 40, withLabels(map[string]string{"app": "a"}))
		protectedLow := testPod("protected-low", 10, 20, withLabels(map[string]string{"app": "b"}))
		node := testNode("forced-two", 100, protectedHigh, protectedLow)
		pdbA := preemption.NewPDB("pdb-a", map[string]string{"app": "a"}, 0)
		pdbB := preemption.NewPDB("pdb-b", map[string]string{"app": "b"}, 0)

		plan, err := preemption.Decide(preemption.Request{
			Preemptor: preemptor,
			Nodes:     []*preemption.Node{node},
			PDBs:      []*preemption.PDB{pdbA, pdbB},
		})
		if err != nil {
			t.Fatalf("Decide returned error: %v", err)
		}
		assertUIDs(t, plan.VictimUIDs, "protected-low")
		if plan.NumPDBViolations != 1 {
			t.Fatalf("NumPDBViolations = %d, want exactly 1", plan.NumPDBViolations)
		}
	})
}

func TestCountPDBViolationsCountsPDBsNotVictims(t *testing.T) {
	webOne := testPod("web-1", 10, 1, withLabels(map[string]string{"app": "web"}))
	webTwo := testPod("web-2", 10, 1, withLabels(map[string]string{"app": "web"}))
	zeroBudget := preemption.NewPDB("web-zero", map[string]string{"app": "web"}, 0)

	if got := preemption.CountPDBViolations(
		[]*preemption.PDB{zeroBudget},
		[]*preemption.Pod{webOne, webTwo},
		[]*preemption.Pod{webOne, webTwo},
	); got != 1 {
		t.Fatalf("zero-budget PDB with two selected victims count = %d, want 1", got)
	}

	oneAllowed := preemption.NewPDB("web-one-disruption", map[string]string{"app": "web"}, 1)
	if got := preemption.CountPDBViolations(
		[]*preemption.PDB{oneAllowed},
		[]*preemption.Pod{webOne},
		[]*preemption.Pod{webOne, webTwo},
	); got != 0 {
		t.Fatalf("one allowed disruption should not violate PDB, got %d", got)
	}
}

func TestPickOneNodeForPreemptionFiveCriteria(t *testing.T) {
	oldTime := time.Date(2026, time.January, 1, 0, 0, 0, 0, time.UTC)
	newTime := time.Date(2026, time.January, 2, 0, 0, 0, 0, time.UTC)
	baseTime := time.Date(2026, time.January, 3, 0, 0, 0, 0, time.UTC)

	tests := []struct {
		name       string
		candidates []*preemption.Candidate
		wantNode   string
	}{
		{
			name: "minimum PDB violations",
			candidates: []*preemption.Candidate{
				{NodeName: "more-pdb", NumPDBViolations: 2, HighestPriority: 1, PrioritySum: 1, VictimCount: 1, LatestStartedAt: newTime},
				{NodeName: "fewer-pdb", NumPDBViolations: 0, HighestPriority: 100, PrioritySum: 100, VictimCount: 1, LatestStartedAt: oldTime},
			},
			wantNode: "fewer-pdb",
		},
		{
			name: "minimum highest victim priority",
			candidates: []*preemption.Candidate{
				{NodeName: "higher-highest", NumPDBViolations: 0, HighestPriority: 50, PrioritySum: 50, VictimCount: 1},
				{NodeName: "lower-highest", NumPDBViolations: 0, HighestPriority: 10, PrioritySum: 10, VictimCount: 1},
			},
			wantNode: "lower-highest",
		},
		{
			name: "priority sum precedes victim count",
			candidates: []*preemption.Candidate{
				{NodeName: "lower-sum-more-victims", NumPDBViolations: 0, HighestPriority: 50, PrioritySum: -50, VictimCount: 2},
				{NodeName: "higher-sum-fewer-victims", NumPDBViolations: 0, HighestPriority: 50, PrioritySum: 50, VictimCount: 1},
			},
			wantNode: "lower-sum-more-victims",
		},
		{
			name: "minimum victim count",
			candidates: []*preemption.Candidate{
				{NodeName: "more-victims", NumPDBViolations: 0, HighestPriority: 60, PrioritySum: 60, VictimCount: 3},
				{NodeName: "fewer-victims", NumPDBViolations: 0, HighestPriority: 60, PrioritySum: 60, VictimCount: 2},
			},
			wantNode: "fewer-victims",
		},
		{
			name: "latest victim start time wins",
			candidates: []*preemption.Candidate{
				{NodeName: "older-victim", NumPDBViolations: 0, HighestPriority: 10, PrioritySum: 10, VictimCount: 1, LatestStartedAt: oldTime},
				{NodeName: "younger-victim", NumPDBViolations: 0, HighestPriority: 10, PrioritySum: 10, VictimCount: 1, LatestStartedAt: newTime},
			},
			wantNode: "younger-victim",
		},
		{
			name: "fully tied candidates retain input order",
			candidates: []*preemption.Candidate{
				{NodeName: "first", NumPDBViolations: 0, HighestPriority: 10, PrioritySum: 10, VictimCount: 1, LatestStartedAt: baseTime},
				{NodeName: "second", NumPDBViolations: 0, HighestPriority: 10, PrioritySum: 10, VictimCount: 1, LatestStartedAt: baseTime},
			},
			wantNode: "first",
		},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			winner := preemption.PickOneNodeForPreemption(test.candidates)
			if winner == nil {
				t.Fatal("PickOneNodeForPreemption returned nil")
			}
			if winner.NodeName != test.wantNode {
				t.Fatalf("winner = %q, want %q", winner.NodeName, test.wantNode)
			}
		})
	}

	if preemption.PickOneNodeForPreemption(nil) != nil {
		t.Fatal("empty candidate list must return nil")
	}
}

func TestDecideSelectsYoungerVictimAcrossNodes(t *testing.T) {
	preemptor := testPod("preemptor", 1000, 10)
	oldVictim := testPod("old-victim", 10, 95, withCreatedAt(time.Date(2026, time.January, 1, 0, 0, 0, 0, time.UTC)))
	youngVictim := testPod("young-victim", 10, 95, withCreatedAt(time.Date(2026, time.January, 2, 0, 0, 0, 0, time.UTC)))
	oldNode := testNode("old-node", 100, oldVictim)
	youngNode := testNode("young-node", 100, youngVictim)

	plan, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{oldNode, youngNode},
	})
	if err != nil {
		t.Fatalf("Decide returned error: %v", err)
	}
	if plan.NodeName != "young-node" {
		t.Fatalf("cross-node winner = %q, want young-node", plan.NodeName)
	}
	assertUIDs(t, plan.VictimUIDs, "young-victim")
}

func TestHigherPriorityNominatedReservationProtectsNode(t *testing.T) {
	preemptor := testPod("new-preemptor", 100, 50)
	reservedNominated := testPod("high-nominated", 200, 10,
		withNominatedNodeName("reserved-node"),
	)
	reservedNode := &preemption.Node{
		Name:          "reserved-node",
		Capacity:      preemption.CPUResources(100),
		Pods:          []*preemption.Pod{testPod("reserved-low", 10, 90)},
		NominatedPods: []*preemption.Pod{reservedNominated},
	}
	freeNode := testNode("free-node", 100, testPod("free-low", 10, 60))

	plan, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{reservedNode, freeNode},
	})
	if err != nil {
		t.Fatalf("Decide returned error: %v", err)
	}
	if plan.NodeName != "free-node" {
		t.Fatalf("plan node = %q, want free-node", plan.NodeName)
	}
	assertUIDs(t, plan.VictimUIDs, "free-low")

	_, err = preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{reservedNode},
	})
	var noCandidate *preemption.NoCandidateError
	if !errors.As(err, &noCandidate) {
		t.Fatalf("only reserved node error = %T %v, want *NoCandidateError", err, err)
	}
	if !errors.Is(err, preemption.ErrNoCandidate) {
		t.Fatalf("error should wrap ErrNoCandidate: %v", err)
	}
}

func TestPreemptorOwnNominationRestrictsTargetNode(t *testing.T) {
	preemptor := testPod("nominated-preemptor", 100, 10,
		withNominatedNodeName("target-node"),
	)
	target := testNode("target-node", 100, testPod("target-low", 10, 95))
	other := testNode("other-node", 100, testPod("other-low", 10, 95))

	plan, err := preemption.Decide(preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{other, target},
	})
	if err != nil {
		t.Fatalf("Decide returned error: %v", err)
	}
	if plan.NodeName != "target-node" || plan.NominatedNodeName != "target-node" {
		t.Fatalf("plan = node %q nomination %q, want target-node", plan.NodeName, plan.NominatedNodeName)
	}
}

func TestHardAffinityAndAntiAffinity(t *testing.T) {
	t.Run("node selector rejects mismatched candidate", func(t *testing.T) {
		preemptor := testPod("zone-pre", 100, 10)
		preemptor.Affinity.NodeSelector = map[string]string{"zone": "a"}
		wrongZone := &preemption.Node{
			Name:     "zone-b",
			Labels:   map[string]string{"zone": "b"},
			Capacity: preemption.CPUResources(100),
			Pods:     []*preemption.Pod{testPod("wrong-low", 10, 95)},
		}
		rightZone := &preemption.Node{
			Name:     "zone-a",
			Labels:   map[string]string{"zone": "a"},
			Capacity: preemption.CPUResources(100),
			Pods:     []*preemption.Pod{testPod("right-low", 10, 95)},
		}

		plan, err := preemption.Decide(preemption.Request{
			Preemptor: preemptor,
			Nodes:     []*preemption.Node{wrongZone, rightZone},
		})
		if err != nil {
			t.Fatalf("Decide returned error: %v", err)
		}
		if plan.NodeName != "zone-a" {
			t.Fatalf("winner = %q, want zone-a", plan.NodeName)
		}
		assertUIDs(t, plan.VictimUIDs, "right-low")
	})

	t.Run("pod anti-affinity keeps matching pod sacrificed", func(t *testing.T) {
		preemptor := testPod("anti-pre", 100, 10)
		preemptor.Affinity.RequiredPodAntiAffinity = []preemption.AffinityTerm{{
			Selector: preemption.LabelSelector{"role": "database"},
		}}
		database := testPod("database-victim", 10, 80, withLabels(map[string]string{"role": "database"}))
		node := testNode("anti-node", 100, database)

		result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
		if err != nil {
			t.Fatalf("SolveNode returned error: %v", err)
		}
		if !result.Feasible {
			t.Fatalf("node should be feasible after removing database: %s", result.Reason)
		}
		assertUIDs(t, result.VictimUIDs, "database-victim")
	})

	t.Run("required pod affinity already absent after removing low pods rejects node", func(t *testing.T) {
		preemptor := testPod("affinity-pre", 100, 10)
		preemptor.Affinity.RequiredPodAffinity = []preemption.AffinityTerm{{
			Selector: preemption.LabelSelector{"tier": "cache"},
		}}
		cacheLow := testPod("cache-low", 10, 1, withLabels(map[string]string{"tier": "cache"}))
		resourceLow := testPod("resource-low", 20, 90)
		node := testNode("affinity-node", 100, cacheLow, resourceLow)

		result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
		if err != nil {
			t.Fatalf("SolveNode returned error: %v", err)
		}
		if result.Feasible {
			t.Fatal("node must be rejected when required affinity disappears with all low-priority pods")
		}
	})

	t.Run("required pod affinity satisfied by higher priority pod", func(t *testing.T) {
		preemptor := testPod("affinity-pre", 100, 10)
		preemptor.Affinity.RequiredPodAffinity = []preemption.AffinityTerm{{
			Selector: preemption.LabelSelector{"tier": "cache"},
		}}
		cacheHigh := testPod("cache-high", 200, 1, withLabels(map[string]string{"tier": "cache"}))
		resourceLow := testPod("resource-low", 10, 95)
		node := testNode("affinity-ok", 100, cacheHigh, resourceLow)

		result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
		if err != nil {
			t.Fatalf("SolveNode returned error: %v", err)
		}
		if !result.Feasible {
			t.Fatalf("node should satisfy affinity with high-priority cache: %s", result.Reason)
		}
		assertUIDs(t, result.VictimUIDs, "resource-low")
	})
}

func TestMultiDimensionalResourcesAndExtendedResources(t *testing.T) {
	node := &preemption.Node{
		Name: "multi-resource-node",
		Capacity: preemption.ResourceList{
			preemption.ResourceCPU:    1000,
			preemption.ResourceMemory: 1024,
			"nvidia.com/gpu":          1,
		},
		Pods: []*preemption.Pod{
			testPod("high-cpu", 200, 200, withMemory(128)),
			testPod("low-multi", 10, 500, withMemory(512), withExtendedResource("nvidia.com/gpu", 1)),
		},
	}
	preemptor := testPod("multi-preemptor", 100, 800,
		withMemory(800),
		withExtendedResource("nvidia.com/gpu", 1),
	)

	result, err := preemption.SolveNode(node, preemptor, nil, node.Pods)
	if err != nil {
		t.Fatalf("SolveNode returned error: %v", err)
	}
	if !result.Feasible {
		t.Fatalf("multi-resource node should be feasible after removing low pod: %s", result.Reason)
	}
	assertUIDs(t, result.VictimUIDs, "low-multi")

	gpuFullNode := &preemption.Node{
		Name: "gpu-full",
		Capacity: preemption.ResourceList{
			preemption.ResourceCPU: 1000,
			"nvidia.com/gpu":       1,
		},
		Pods: []*preemption.Pod{
			testPod("gpu-high", 200, 100, withExtendedResource("nvidia.com/gpu", 1)),
			testPod("cpu-low", 10, 500),
		},
	}
	gpuPreemptor := testPod("gpu-preemptor", 100, 100, withExtendedResource("nvidia.com/gpu", 1))
	gpuResult, err := preemption.SolveNode(gpuFullNode, gpuPreemptor, nil, gpuFullNode.Pods)
	if err != nil {
		t.Fatalf("SolveNode gpu-full error: %v", err)
	}
	if gpuResult.Feasible {
		t.Fatal("node with a higher-priority GPU holder must remain infeasible after removing low-priority pods")
	}
}

func TestDecideIsDeterministicAndDoesNotMutateSnapshot(t *testing.T) {
	preemptor := testPod("stable-pre", 100, 50)
	protected := testPod("stable-protected", 20, 40, withLabels(map[string]string{"app": "web"}))
	ordinary := testPod("stable-ordinary", 90, 20)
	node := testNode("stable-node", 100, ordinary, protected)
	pdb := preemption.NewPDB("stable-pdb", map[string]string{"app": "web"}, 0)
	originalPodOrder := []string{node.Pods[0].UID, node.Pods[1].UID}
	request := preemption.Request{
		Preemptor: preemptor,
		Nodes:     []*preemption.Node{node},
		PDBs:      []*preemption.PDB{pdb},
	}

	first, err := preemption.Decide(request)
	if err != nil {
		t.Fatalf("first Decide error: %v", err)
	}
	second, err := preemption.Decide(request)
	if err != nil {
		t.Fatalf("second Decide error: %v", err)
	}
	if len(first.VictimUIDs) != len(second.VictimUIDs) || first.VictimUIDs[0] != second.VictimUIDs[0] {
		t.Fatalf("plans differ: %v vs %v", first.VictimUIDs, second.VictimUIDs)
	}
	if len(node.Pods) != 2 {
		t.Fatalf("Decide mutated node pods: %d", len(node.Pods))
	}
	if node.Pods[0].UID != originalPodOrder[0] || node.Pods[1].UID != originalPodOrder[1] {
		t.Fatalf("node snapshot order changed: %v, want %v",
			[]string{node.Pods[0].UID, node.Pods[1].UID}, originalPodOrder)
	}
}
