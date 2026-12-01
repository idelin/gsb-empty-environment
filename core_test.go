package scheduler

import (
	"errors"
	"reflect"
	"testing"
)

func testNode(name string, cpu, memory int64, labels Labels) Node {
	return Node{
		Name:        name,
		Labels:      labels,
		Allocatable: Resources{ResourceCPU: cpu, ResourceMemory: memory},
	}
}

func testPod(name, namespace, node string, priority int32, labels Labels, requests Resources) Pod {
	return Pod{
		Name:      name,
		Namespace: namespace,
		NodeName:  node,
		Priority:  priority,
		Labels:    labels,
		Requests:  requests,
	}
}

func TestFilterJointResourcesAndTaints(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		{
			Name:   "gpu-node",
			Labels: Labels{"zone": "a"},
			Taints: []Taint{{Key: "dedicated", Value: "gpu", Effect: TaintEffectNoSchedule}},
			Allocatable: Resources{
				ResourceCPU:        1000,
				ResourceMemory:     1 << 30,
				ResourceGPU:        1,
				"example.com/fpga": 2,
			},
		},
		{
			Name:   "small-node",
			Labels: Labels{"zone": "b"},
			Allocatable: Resources{
				ResourceCPU:        500,
				ResourceMemory:     1 << 30,
				ResourceGPU:        0,
				"example.com/fpga": 10,
			},
		},
	}
	snapshot := NewSnapshot(nodes, nil)
	target := testPod("trainer", "ml", "", 10, Labels{"app": "trainer"}, Resources{
		ResourceCPU:        900,
		ResourceMemory:     900 << 20,
		ResourceGPU:        1,
		"example.com/fpga": 2,
	})
	target.Tolerations = []Toleration{{Key: "dedicated", Operator: TolerationOpEqual, Value: "gpu", Effect: TaintEffectNoSchedule}}

	result := NewFramework().Filter(snapshot, &target)
	want := []string{"gpu-node"}
	if !reflect.DeepEqual(result.Feasible, want) {
		t.Fatalf("feasible nodes = %v, want %v (rejections: %v)", result.Feasible, want, result.Rejected)
	}

	target.Tolerations = nil
	noToleration := NewFramework().Filter(snapshot, &target)
	if len(noToleration.Feasible) != 0 {
		t.Fatalf("tainted node should be rejected without toleration: %v", noToleration.Feasible)
	}
}

func TestTopologySpreadMultiDomainBoundary(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("a", 4000, 8<<30, Labels{"zone": "A"}),
		testNode("b", 4000, 8<<30, Labels{"zone": "B"}),
		testNode("c", 4000, 8<<30, Labels{"zone": "C"}),
		testNode("d", 4000, 8<<30, Labels{"zone": "D"}),
	}
	pods := []Pod{
		testPod("web-a", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-b", "default", "b", 1, Labels{"app": "web"}, nil),
		testPod("web-c", "default", "c", 1, Labels{"app": "web"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web-new", "default", "", 5, Labels{"app": "web"}, Resources{ResourceCPU: 100})
	target.TopologySpreadConstraints = []TopologySpreadConstraint{{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: DoNotSchedule,
		LabelSelector:     LabelSelector{MatchLabels: Labels{"app": "web"}},
	}}

	result := NewFramework().Filter(snapshot, &target)
	if !reflect.DeepEqual(result.Feasible, []string{"d"}) {
		t.Fatalf("feasible = %v, want [d]; rejections=%v", result.Feasible, result.Rejected)
	}

	target.TopologySpreadConstraints[0].MinDomains = 3
	result = NewFramework().Filter(snapshot, &target)
	if !reflect.DeepEqual(result.Feasible, []string{"d"}) {
		t.Fatalf("minDomains=3 feasible = %v, want [d]; rejections=%v", result.Feasible, result.Rejected)
	}
}

func TestTopologySpreadMinDomainsBlocksWhenDomainCountIsInsufficient(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("a", 4000, 8<<30, Labels{"zone": "A"}),
		testNode("b", 4000, 8<<30, Labels{"zone": "B"}),
	}
	pods := []Pod{
		testPod("web-a", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-b", "default", "b", 1, Labels{"app": "web"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web-new", "default", "", 5, Labels{"app": "web"}, Resources{ResourceCPU: 100})
	target.TopologySpreadConstraints = []TopologySpreadConstraint{{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: DoNotSchedule,
		MinDomains:        3,
		LabelSelector:     LabelSelector{MatchLabels: Labels{"app": "web"}},
	}}

	result := NewFramework().Filter(snapshot, &target)
	if len(result.Feasible) != 0 {
		t.Fatalf("minDomains=3 should force global minimum to zero, feasible=%v", result.Feasible)
	}
	target.TopologySpreadConstraints[0].MinDomains = 1
	result = NewFramework().Filter(snapshot, &target)
	if len(result.Feasible) != 2 {
		t.Fatalf("with minDomains=1 both balanced domains should work, feasible=%v", result.Feasible)
	}
}

func TestMultipleTopologySpreadConstraints(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 4000, 8<<30, Labels{"zone": "A", "rack": "r1"}),
		testNode("n2", 4000, 8<<30, Labels{"zone": "A", "rack": "r2"}),
		testNode("n3", 4000, 8<<30, Labels{"zone": "B", "rack": "r1"}),
	}
	pods := []Pod{
		testPod("web-1", "default", "n1", 1, Labels{"app": "web"}, nil),
		testPod("web-2", "default", "n3", 1, Labels{"app": "web"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web-new", "default", "", 5, Labels{"app": "web"}, nil)
	selector := LabelSelector{MatchLabels: Labels{"app": "web"}}
	target.TopologySpreadConstraints = []TopologySpreadConstraint{
		{MaxSkew: 1, TopologyKey: "zone", WhenUnsatisfiable: DoNotSchedule, LabelSelector: selector},
		{MaxSkew: 1, TopologyKey: "rack", WhenUnsatisfiable: DoNotSchedule, LabelSelector: selector},
	}

	result := NewFramework().Filter(snapshot, &target)
	if !reflect.DeepEqual(result.Feasible, []string{"n2"}) {
		t.Fatalf("feasible = %v, want [n2]; rejections=%v", result.Feasible, result.Rejected)
	}
}

func TestScheduleAnywayDoesNotFilterButAffectsScore(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("a", 4000, 8<<30, Labels{"zone": "A"}),
		testNode("b", 4000, 8<<30, Labels{"zone": "B"}),
	}
	pods := []Pod{
		testPod("web-a1", "default", "a", 1, Labels{"app": "web"}, nil),
		testPod("web-a2", "default", "a", 1, Labels{"app": "web"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web-new", "default", "", 5, Labels{"app": "web"}, nil)
	target.TopologySpreadConstraints = []TopologySpreadConstraint{{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: ScheduleAnyway,
		LabelSelector:     LabelSelector{MatchLabels: Labels{"app": "web"}},
	}}

	framework := NewScheduler()
	filtered := framework.Filter(snapshot, &target)
	if !reflect.DeepEqual(filtered.Feasible, []string{"a", "b"}) {
		t.Fatalf("ScheduleAnyway should not filter: %v", filtered.Feasible)
	}
	result, err := framework.Schedule(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if result.Node != "b" {
		t.Fatalf("soft topology spread should prefer B, got %s", result.Node)
	}
}

func TestPreferredPodAntiAffinity(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 4000, 8<<30, Labels{"kubernetes.io/hostname": "n1"}),
		testNode("n2", 4000, 8<<30, Labels{"kubernetes.io/hostname": "n2"}),
	}
	pods := []Pod{
		testPod("cache", "default", "n1", 1, Labels{"app": "cache"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web", "default", "", 5, Labels{"app": "web"}, nil)
	target.Affinity = &Affinity{
		PodAntiAffinity: &PodAntiAffinity{
			Preferred: []WeightedPodAffinityTerm{{
				Weight: 100,
				Term: PodAffinityTerm{
					LabelSelector: LabelSelector{MatchLabels: Labels{"app": "cache"}},
					TopologyKey:   "kubernetes.io/hostname",
				},
			}},
		},
	}
	result, err := NewScheduler().Schedule(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if result.Node != "n2" {
		t.Fatalf("preferred anti-affinity should choose n2, got %s", result.Node)
	}
}

func TestPreferredAffinityAndDeterministicTieBreak(t *testing.T) {
	t.Parallel()
	nodes := []Node{
		testNode("n1", 4000, 8<<30, nil),
		testNode("n2", 4000, 8<<30, nil),
	}
	pods := []Pod{
		testPod("cache", "default", "n1", 1, Labels{"app": "cache"}, nil),
	}
	snapshot := NewSnapshot(nodes, pods)
	target := testPod("web", "default", "", 5, Labels{"app": "web"}, nil)
	target.Affinity = &Affinity{
		PodAffinity: &PodAffinity{
			Preferred: []WeightedPodAffinityTerm{{
				Weight: 100,
				Term: PodAffinityTerm{
					LabelSelector: LabelSelector{MatchLabels: Labels{"app": "cache"}},
					TopologyKey:   "kubernetes.io/hostname",
				},
			}},
		},
	}
	nodes[0].Labels = Labels{"kubernetes.io/hostname": "n1"}
	nodes[1].Labels = Labels{"kubernetes.io/hostname": "n2"}
	snapshot = NewSnapshot(nodes, pods)

	result, err := NewScheduler().Schedule(snapshot, &target)
	if err != nil {
		t.Fatal(err)
	}
	if result.Node != "n1" {
		t.Fatalf("preferred affinity should choose n1, got %s", result.Node)
	}

	emptyNodes := []Node{testNode("n2", 4000, 8<<30, nil), testNode("n1", 4000, 8<<30, nil)}
	emptyTarget := testPod("plain", "default", "", 1, nil, nil)
	plain, err := NewScheduler().Schedule(NewSnapshot(emptyNodes, nil), &emptyTarget)
	if err != nil {
		t.Fatal(err)
	}
	if plain.Node != "n1" {
		t.Fatalf("lexical node tie-break should choose n1, got %s", plain.Node)
	}
}

type fixedScorePlugin struct {
	name   string
	scores map[string]int64
}

func (p fixedScorePlugin) Name() string { return p.name }

func (p fixedScorePlugin) Score(_ *Snapshot, _ *Pod, node *Node) int64 {
	return p.scores[node.Name]
}

func TestWeightNormalizationAndLexicographicTieBreak(t *testing.T) {
	t.Parallel()
	framework := NewFramework(Config{
		Weights: map[string]int{
			PluginResourceFit:        0,
			PluginBalancedAllocation: 0,
			PluginTaintToleration:    0,
			PluginPodAffinity:        0,
			PluginPodAntiAffinity:    0,
			PluginTopologySpread:     0,
			"A":                      1,
			"B":                      1,
		},
		ScorePlugins: []ScorePlugin{
			fixedScorePlugin{name: "A", scores: map[string]int64{"n1": 100, "n2": 0}},
			fixedScorePlugin{name: "B", scores: map[string]int64{"n1": 0, "n2": 100}},
		},
	})
	snapshot := NewSnapshot([]Node{
		testNode("n2", 1000, 1<<30, nil),
		testNode("n1", 1000, 1<<30, nil),
	}, nil)
	target := testPod("p", "default", "", 1, nil, nil)
	scores, err := framework.ScoreNodes(snapshot, &target, nil)
	if err != nil {
		t.Fatal(err)
	}
	if scores[0].Node != "n1" || scores[0].Score != 50 || scores[1].Score != 50 {
		t.Fatalf("unexpected scores: %+v", scores)
	}

	if _, err := framework.Schedule(snapshot, &target); err != nil {
		t.Fatal(err)
	}
}

func TestCopyOnWriteRollback(t *testing.T) {
	t.Parallel()
	snapshot := NewSnapshot(
		[]Node{testNode("n1", 2000, 4<<30, nil)},
		[]Pod{testPod("old", "default", "n1", 1, nil, Resources{ResourceCPU: 100})},
	)
	oldKey := "default/old"
	txn := snapshot.Txn()
	if err := txn.Evict(oldKey); err != nil {
		t.Fatal(err)
	}
	if err := txn.Bind(&Pod{Name: "new", Namespace: "default", NodeName: "n1"}); err != nil {
		t.Fatal(err)
	}
	if _, ok := txn.viewPod(oldKey); ok {
		t.Fatal("old pod should be absent from transaction view")
	}
	if _, ok := txn.viewPod("default/new"); !ok {
		t.Fatal("new pod should be present in transaction view")
	}
	txn.Rollback()
	if _, ok := txn.viewPod(oldKey); !ok {
		t.Fatal("rollback should restore old pod")
	}
	if _, ok := txn.viewPod("default/new"); ok {
		t.Fatal("rollback should remove new pod")
	}
	if len(snapshot.Pods()) != 1 || snapshot.Pods()[0].Name != "old" {
		t.Fatal("base snapshot was mutated")
	}

	nodes := snapshot.Nodes()
	nodes[0].Name = "mutated"
	if snapshot.Nodes()[0].Name != "n1" {
		t.Fatal("Snapshot.Nodes must return copies")
	}
}

func TestFailedScheduleHasNoSideEffects(t *testing.T) {
	t.Parallel()
	node := testNode("n1", 100, 1<<20, nil)
	node.Taints = []Taint{{Key: "blocked", Effect: TaintEffectNoSchedule}}
	snapshot := NewSnapshot([]Node{node}, nil)
	beforeNodes := snapshot.NodeNames()
	beforePods := len(snapshot.Pods())
	target := testPod("p", "default", "", 10, nil, nil)

	_, err := NewScheduler().Schedule(snapshot, &target)
	if !errors.Is(err, ErrNoFeasibleNodes) {
		t.Fatalf("expected ErrNoFeasibleNodes, got %v", err)
	}
	if !reflect.DeepEqual(snapshot.NodeNames(), beforeNodes) || len(snapshot.Pods()) != beforePods {
		t.Fatal("failed schedule changed the input snapshot")
	}
}
