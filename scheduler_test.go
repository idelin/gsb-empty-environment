package scheduler

import (
	"errors"
	"reflect"
	"testing"
)

func TestTopologySpreadCountsEmptyDomains(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{
			testNode("n-a", 100, map[string]string{"zone": "a"}),
			testNode("n-b", 100, map[string]string{"zone": "b"}),
			testNode("n-c", 100, map[string]string{"zone": "c"}),
		},
		Pods: []Pod{
			{Name: "a-1", Namespace: "default", Labels: map[string]string{"app": "train"}, NodeName: "n-a"},
			{Name: "a-2", Namespace: "default", Labels: map[string]string{"app": "train"}, NodeName: "n-a"},
			{Name: "b-1", Namespace: "default", Labels: map[string]string{"app": "train"}, NodeName: "n-b"},
			{Name: "b-2", Namespace: "default", Labels: map[string]string{"app": "train"}, NodeName: "n-b"},
		},
	}
	selector := &LabelSelector{MatchLabels: map[string]string{"app": "train"}}
	hard := Pod{
		Name:      "incoming",
		Namespace: "default",
		Labels:    map[string]string{"app": "train"},
		TopologySpreadConstraints: []TopologySpreadConstraint{{
			MaxSkew:           1,
			TopologyKey:       "zone",
			WhenUnsatisfiable: DoNotSchedule,
			LabelSelector:     selector,
		}},
	}

	// Ignoring the empty c domain would make n-b look valid (2 vs 3, skew 1).
	// With the empty domain counted, only n-c produces skew 1.
	if got, want := cluster.FilterNodes(hard), []string{"n-c"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("hard topology candidates = %v, want %v", got, want)
	}
	status := cluster.TopologySpreadStatus(hard, "n-b", hard.TopologySpreadConstraints[0])
	if status.OK || !reflect.DeepEqual(status.DomainCounts, map[string]int{"a": 2, "b": 3, "c": 0}) {
		t.Fatalf("n-b topology status = %+v, want skew violation with empty c=0", status)
	}

	soft := hard
	soft.TopologySpreadConstraints = []TopologySpreadConstraint{{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: ScheduleAnyway,
		LabelSelector:     selector,
	}}
	softCandidates := cluster.FilterNodes(soft)
	if len(softCandidates) != 3 || softCandidates[0] != "n-c" {
		t.Fatalf("soft topology candidates = %v, want n-c first and all nodes allowed", softCandidates)
	}
	softScore, ok := cluster.ScoreNode(soft, "n-b")
	if !ok {
		t.Fatal("n-b unexpectedly failed soft filters")
	}
	bestScore, ok := cluster.ScoreNode(soft, "n-c")
	if !ok || bestScore <= softScore {
		t.Fatalf("n-c score %d must beat penalized n-b score %d", bestScore, softScore)
	}
}

func TestGangMissingOneMemberRollsBack(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{
			testNode("n-1", 4, nil),
			testNode("n-2", 4, nil),
			{
				Name:        "n-3",
				Allocatable: ResourceList{ResourceCPU: 4},
				Taints:      []Taint{{Key: "dedicated", Value: "train", Effect: TaintNoSchedule}},
			},
		},
	}
	pods := []Pod{
		{Name: "worker-0", Namespace: "default", GroupName: "job", Resources: ResourceList{ResourceCPU: 3}},
		{Name: "worker-1", Namespace: "default", GroupName: "job", Resources: ResourceList{ResourceCPU: 3}},
		{Name: "worker-2", Namespace: "default", GroupName: "job", Resources: ResourceList{ResourceCPU: 3}},
	}
	before := cluster.Clone()

	_, err := cluster.ScheduleGang(PodGroup{Name: "job", MinMember: 3, Pods: pods})
	if !errors.Is(err, ErrGangUnschedulable) {
		t.Fatalf("ScheduleGang error = %v, want ErrGangUnschedulable", err)
	}
	if !reflect.DeepEqual(cluster, before) {
		t.Fatalf("failed gang changed the cluster:\n got: %#v\nwant: %#v", cluster, before)
	}
	if len(cluster.Pods) != 0 {
		t.Fatalf("failed gang left %d pods behind", len(cluster.Pods))
	}
}

func TestGangAntiAffinityUsesReservedMembers(t *testing.T) {
	antiAffinity := func() *Affinity {
		return &Affinity{PodAntiAffinity: &PodAntiAffinity{
			Required: []PodAffinityTerm{{
				LabelSelector: &LabelSelector{MatchLabels: map[string]string{"app": "train"}},
				TopologyKey:   "kubernetes.io/hostname",
			}},
		}}
	}
	cluster := &Cluster{Nodes: []Node{
		testNode("n-1", 8, map[string]string{"kubernetes.io/hostname": "n-1"}),
		testNode("n-2", 8, map[string]string{"kubernetes.io/hostname": "n-2"}),
	}}
	pods := []Pod{
		{
			Name: "worker-0", Namespace: "default", GroupName: "job",
			Labels: map[string]string{"app": "train"}, Resources: ResourceList{ResourceCPU: 1},
			Affinity: antiAffinity(),
		},
		{
			Name: "worker-1", Namespace: "default", GroupName: "job",
			Labels: map[string]string{"app": "train"}, Resources: ResourceList{ResourceCPU: 1},
			Affinity: antiAffinity(),
		},
	}
	result, err := cluster.ScheduleGang(PodGroup{Name: "job", MinMember: 2, Pods: pods})
	if err != nil {
		t.Fatalf("ScheduleGang: %v", err)
	}
	if result.Placements[0].NodeName == result.Placements[1].NodeName {
		t.Fatalf("anti-affine gang members landed on the same node: %+v", result.Placements)
	}

	// Reverse-direction anti-affinity from an existing pod must also exclude
	// its node for every member of the gang.
	clusterWithAnchor := &Cluster{
		Nodes: cluster.Nodes,
		Pods: []Pod{{
			Name: "anchor", Namespace: "default", NodeName: "n-1",
			Labels: map[string]string{"app": "database"},
			Affinity: &Affinity{PodAntiAffinity: &PodAntiAffinity{
				Required: []PodAffinityTerm{{
					LabelSelector: &LabelSelector{MatchLabels: map[string]string{"app": "train"}},
					TopologyKey:   "kubernetes.io/hostname",
				}},
			}},
		}},
	}
	before := clusterWithAnchor.Clone()
	_, err = clusterWithAnchor.ScheduleGang(PodGroup{Name: "job", MinMember: 2, Pods: pods})
	if !errors.Is(err, ErrGangUnschedulable) {
		t.Fatalf("gang with anchor error = %v, want ErrGangUnschedulable", err)
	}
	if !reflect.DeepEqual(clusterWithAnchor, before) {
		t.Fatal("failed anti-affinity gang left partial state")
	}
}

func TestGangTopologyUsesReservedMembers(t *testing.T) {
	cluster := &Cluster{Nodes: []Node{
		testNode("n-a", 8, map[string]string{"zone": "a"}),
		testNode("n-b", 8, map[string]string{"zone": "b"}),
	}}
	constraint := TopologySpreadConstraint{
		MaxSkew:           1,
		TopologyKey:       "zone",
		WhenUnsatisfiable: DoNotSchedule,
		LabelSelector:     &LabelSelector{MatchLabels: map[string]string{"app": "train"}},
	}
	group := PodGroup{
		Name: "job", MinMember: 2,
		Pods: []Pod{
			{Name: "worker-0", Namespace: "default", GroupName: "job",
				Labels: map[string]string{"app": "train"}, Resources: ResourceList{ResourceCPU: 1},
				TopologySpreadConstraints: []TopologySpreadConstraint{constraint}},
			{Name: "worker-1", Namespace: "default", GroupName: "job",
				Labels: map[string]string{"app": "train"}, Resources: ResourceList{ResourceCPU: 1},
				TopologySpreadConstraints: []TopologySpreadConstraint{constraint}},
		},
	}
	result, err := cluster.ScheduleGang(group)
	if err != nil {
		t.Fatalf("ScheduleGang: %v", err)
	}
	zones := map[string]string{}
	for _, placement := range result.Placements {
		zones[placement.Pod.Name] = placement.Pod.NodeName
	}
	if zones["worker-0"] == zones["worker-1"] {
		t.Fatalf("provisional topology placement was ignored: %+v", result.Placements)
	}
}

func TestPreemptionChoosesPDBAndPriorityOptimalVictims(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{
			testNode("n-db", 2, nil),
			testNode("n-cache", 2, nil),
			testNode("n-api", 2, nil),
			testNode("n-green-1", 2, nil),
			testNode("n-green-2", 2, nil),
			testNode("n-blue-1", 2, nil),
			testNode("n-blue-2", 2, nil),
		},
		Pods: []Pod{
			{Name: "db-a", Namespace: "default", NodeName: "n-db", Priority: 1,
				Labels: map[string]string{"app": "db"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "db-b", Namespace: "default", NodeName: "n-db", Priority: 1,
				Labels: map[string]string{"app": "db"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "cache-a", Namespace: "default", NodeName: "n-cache", Priority: 5,
				Labels: map[string]string{"app": "cache"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "cache-b", Namespace: "default", NodeName: "n-cache", Priority: 5,
				Labels: map[string]string{"app": "cache"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "api-a", Namespace: "default", NodeName: "n-api", Priority: 1,
				Labels: map[string]string{"app": "api"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "api-b", Namespace: "default", NodeName: "n-api", Priority: 1,
				Labels: map[string]string{"app": "api"}, Resources: ResourceList{ResourceCPU: 1}},
			{Name: "green-a", Namespace: "default", NodeName: "n-green-1", Priority: 1,
				Labels: map[string]string{"app": "green"}, Resources: ResourceList{ResourceCPU: 2}},
			{Name: "green-b", Namespace: "default", NodeName: "n-green-2", Priority: 1,
				Labels: map[string]string{"app": "green"}, Resources: ResourceList{ResourceCPU: 2}},
			{Name: "blue-a", Namespace: "default", NodeName: "n-blue-1", Priority: 3,
				Labels: map[string]string{"app": "blue"}, Resources: ResourceList{ResourceCPU: 2}},
			{Name: "blue-b", Namespace: "default", NodeName: "n-blue-2", Priority: 3,
				Labels: map[string]string{"app": "blue"}, Resources: ResourceList{ResourceCPU: 2}},
		},
		PDBs: []PodDisruptionBudget{
			{Name: "db", Namespace: "default", MinAvailable: 1,
				Selector: LabelSelector{MatchLabels: map[string]string{"app": "db"}}},
			{Name: "api", Namespace: "default", MinAvailable: 1,
				Selector: LabelSelector{MatchLabels: map[string]string{"app": "api"}}},
			{Name: "green", Namespace: "default", MinAvailable: 1,
				Selector: LabelSelector{MatchLabels: map[string]string{"app": "green"}}},
		},
	}
	high := Pod{
		Name: "trainer", Namespace: "default", Priority: 20,
		Resources: ResourceList{ResourceCPU: 2},
	}

	plan, err := cluster.PlanPreemption(high)
	if err != nil {
		t.Fatalf("PlanPreemption: %v", err)
	}
	if got, want := victimNames(plan.Victims), []string{"default/blue-a"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("victims = %v, want %v", got, want)
	}
	if plan.Cost.PDBsAffected != 0 || plan.Cost.MaxVictimPriority != 3 || plan.Cost.VictimCount != 1 {
		t.Fatalf("cost = %+v, want no PDB, highest priority 3, one victim", plan.Cost)
	}
	if len(plan.Placements) != 1 {
		t.Fatalf("placements = %d, want 1", len(plan.Placements))
	}

	if err := cluster.ApplyPreemptionPlan(plan); err != nil {
		t.Fatalf("ApplyPreemptionPlan: %v", err)
	}
	foundTrainer := false
	for _, pod := range cluster.Pods {
		if pod.Key() == "default/blue-a" {
			t.Fatal("victim blue-a still exists after applying plan")
		}
		if pod.Key() == "default/trainer" {
			foundTrainer = true
			if pod.NodeName == "" {
				t.Fatal("trainer was not bound")
			}
		}
	}
	if !foundTrainer {
		t.Fatal("trainer was not added after applying plan")
	}
	if _, _, ok := cluster.evaluatePDBs(plan.Victims); !ok {
		t.Fatal("applied plan breaks a PDB")
	}
}

func TestGangPreemptionIsAtomicAfterEvictions(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{
			testNode("n-1", 4, nil),
			testNode("n-2", 4, nil),
		},
		Pods: []Pod{
			{Name: "old-1", Namespace: "default", NodeName: "n-1", Priority: 1,
				Resources: ResourceList{ResourceCPU: 4}},
			{Name: "old-2", Namespace: "default", NodeName: "n-2", Priority: 1,
				Resources: ResourceList{ResourceCPU: 4}},
		},
	}
	group := PodGroup{
		Name: "new-job", MinMember: 2,
		Pods: []Pod{
			{Name: "new-0", Namespace: "default", GroupName: "new-job", Priority: 10,
				Resources: ResourceList{ResourceCPU: 4}},
			{Name: "new-1", Namespace: "default", GroupName: "new-job", Priority: 10,
				Resources: ResourceList{ResourceCPU: 4}},
		},
	}
	plan, err := cluster.PlanGangPreemption(group)
	if err != nil {
		t.Fatalf("PlanGangPreemption: %v", err)
	}
	if got, want := victimNames(plan.Victims), []string{"default/old-1", "default/old-2"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("victims = %v, want %v", got, want)
	}
	if len(plan.Placements) != 2 {
		t.Fatalf("placements = %d, want 2", len(plan.Placements))
	}
	if err := cluster.ApplyPreemptionPlan(plan); err != nil {
		t.Fatalf("ApplyPreemptionPlan: %v", err)
	}
	if len(cluster.Pods) != 2 {
		t.Fatalf("pod count = %d, want gang members only", len(cluster.Pods))
	}
	for _, pod := range cluster.Pods {
		if pod.GroupName != "new-job" || pod.NodeName == "" {
			t.Fatalf("unexpected pod after gang preemption: %+v", pod)
		}
	}
}

func TestTaintsTolerationsAndPreferredAffinity(t *testing.T) {
	cluster := &Cluster{Nodes: []Node{
		{
			Name:        "gpu-a",
			Labels:      map[string]string{"zone": "a"},
			Allocatable: ResourceList{ResourceCPU: 8, ResourceMemory: 32, ResourceGPU: 2, "example.com/fpga": 1},
			Taints:      []Taint{{Key: "dedicated", Value: "ai", Effect: TaintNoSchedule}},
		},
		testNode("cpu-b", 8, map[string]string{"zone": "b"}),
	}}
	cluster.Nodes[1].Allocatable[ResourceGPU] = 1
	cluster.Nodes[1].Allocatable["example.com/fpga"] = 1
	pod := Pod{
		Name:      "trainee",
		Namespace: "default",
		Resources: ResourceList{ResourceCPU: 2, ResourceMemory: 8, ResourceGPU: 1, "example.com/fpga": 1},
		Affinity: &Affinity{NodeAffinity: &NodeAffinity{
			Preferred: []PreferredSchedulingTerm{{
				Weight: 10,
				Preference: NodeSelectorTerm{MatchExpressions: []NodeSelectorRequirement{{
					Key: "zone", Operator: SelectorIn, Values: []string{"a"},
				}}},
			}},
		}},
	}
	if got, want := cluster.FilterNodes(pod), []string{"cpu-b"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("candidates without toleration = %v, want %v", got, want)
	}
	pod.Tolerations = []Toleration{{Key: "dedicated", Operator: TolerationEqual, Value: "ai", Effect: TaintNoSchedule}}
	placement, err := cluster.PlanPod(pod)
	if err != nil {
		t.Fatalf("PlanPod with toleration: %v", err)
	}
	if placement.NodeName != "gpu-a" {
		t.Fatalf("placement = %s, want preferred gpu-a", placement.NodeName)
	}
}

func TestRequiredPodAffinity(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{
			testNode("n-1", 8, map[string]string{"kubernetes.io/hostname": "n-1"}),
			testNode("n-2", 8, map[string]string{"kubernetes.io/hostname": "n-2"}),
		},
		Pods: []Pod{{
			Name: "database", Namespace: "default", NodeName: "n-1",
			Labels:    map[string]string{"app": "db"},
			Resources: ResourceList{ResourceCPU: 1},
		}},
	}
	pod := Pod{
		Name: "worker", Namespace: "default",
		Resources: ResourceList{ResourceCPU: 1},
		Affinity: &Affinity{PodAffinity: &PodAffinity{
			Required: []PodAffinityTerm{{
				LabelSelector: &LabelSelector{MatchLabels: map[string]string{"app": "db"}},
				TopologyKey:   "kubernetes.io/hostname",
			}},
		}},
	}
	if got, want := cluster.FilterNodes(pod), []string{"n-1"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("required pod affinity candidates = %v, want %v", got, want)
	}
}

func TestUnaffectedUnhealthyPDBDoesNotBlockPreemption(t *testing.T) {
	cluster := &Cluster{
		Nodes: []Node{testNode("n-1", 4, nil)},
		Pods: []Pod{{
			Name: "low", Namespace: "default", NodeName: "n-1", Priority: 1,
			Labels:    map[string]string{"app": "batch"},
			Resources: ResourceList{ResourceCPU: 4},
		}},
		PDBs: []PodDisruptionBudget{{
			Name: "unrelated", Namespace: "default", MinAvailable: 5,
			Selector: LabelSelector{MatchLabels: map[string]string{"app": "absent"}},
		}},
	}
	plan, err := cluster.PlanPreemption(Pod{
		Name: "high", Namespace: "default", Priority: 10,
		Resources: ResourceList{ResourceCPU: 4},
	})
	if err != nil {
		t.Fatalf("PlanPreemption: %v", err)
	}
	if got, want := victimNames(plan.Victims), []string{"default/low"}; !reflect.DeepEqual(got, want) {
		t.Fatalf("victims = %v, want %v", got, want)
	}
}

func TestPreemptionNotNeeded(t *testing.T) {
	cluster := &Cluster{Nodes: []Node{testNode("n-1", 4, nil)}}
	_, err := cluster.PlanPreemption(Pod{
		Name: "small", Namespace: "default", Priority: 10,
		Resources: ResourceList{ResourceCPU: 1},
	})
	if !errors.Is(err, ErrPreemptionNotNeeded) {
		t.Fatalf("error = %v, want ErrPreemptionNotNeeded", err)
	}
}

func testNode(name string, cpu int64, labels map[string]string) Node {
	return Node{
		Name:        name,
		Labels:      labels,
		Allocatable: ResourceList{ResourceCPU: cpu, ResourceMemory: 1024},
	}
}

func victimNames(pods []Pod) []string {
	names := make([]string, len(pods))
	for i, pod := range pods {
		names[i] = pod.Key()
	}
	return names
}
