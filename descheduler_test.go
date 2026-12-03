package descheduler

import (
	"strings"
	"testing"
)

func makePod(namespace, name, node string, cpu float64, labels map[string]string) Pod {
	return Pod{
		Name:      name,
		Namespace: namespace,
		NodeName:  node,
		Requests:  Resources{CPU: cpu, Memory: 1},
		Labels:    labels,
	}
}

func lowConfig() LowNodeUtilizationConfig {
	return LowNodeUtilizationConfig{
		Enabled:        true,
		LowThresholds:  ResourceThresholds{CPU: 20, Memory: 20},
		HighThresholds: ResourceThresholds{CPU: 60, Memory: 60},
	}
}

func TestLowNodeUtilizationEvictsUntilSourceConverges(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "target", Allocatable: Resources{CPU: 10, Memory: 20}},
		},
		Pods: []Pod{
			makePod("default", "over-a", "over", 1, nil),
			makePod("default", "over-b", "over", 1, nil),
			makePod("default", "over-c", "over", 1, nil),
			makePod("default", "target-a", "target", 1, nil),
		},
	}

	result, err := PlanLowNodeUtilization(cluster, lowConfig())
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("expected one eviction, got %d: %+v", len(result.Evictions), result)
	}
	eviction := result.Evictions[0]
	if eviction.NodeName != "over" || eviction.TargetNode != "target" {
		t.Fatalf("unexpected eviction: %+v", eviction)
	}
}

func TestLowNodeUtilizationDoesNothingWithoutLowTarget(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "also-busy", Allocatable: Resources{CPU: 4, Memory: 8}},
		},
		Pods: []Pod{
			makePod("default", "a", "over", 1, nil),
			makePod("default", "b", "over", 1, nil),
			makePod("default", "c", "over", 1, nil),
			makePod("default", "d", "also-busy", 1, nil),
			makePod("default", "e", "also-busy", 1, nil),
			makePod("default", "f", "also-busy", 1, nil),
		},
	}

	result, err := PlanLowNodeUtilization(cluster, lowConfig())
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 0 {
		t.Fatalf("expected no eviction without an underutilized target: %+v", result)
	}
}

func TestLowNodeUtilizationIgnoresPodsThatCannotReduceOverload(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 16}},
			{Name: "target", Allocatable: Resources{CPU: 20, Memory: 40}},
		},
		Pods: []Pod{
			makePod("default", "cpu-a", "over", 1, nil),
			makePod("default", "cpu-b", "over", 1, nil),
			makePod("default", "cpu-c", "over", 1, nil),
			{Name: "memory-only", Namespace: "default", NodeName: "over", Requests: Resources{CPU: 0, Memory: 4}},
		},
	}

	result, err := PlanLowNodeUtilization(cluster, lowConfig())
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("expected one CPU-contributing eviction: %+v", result)
	}
	if result.Evictions[0].PodName == "memory-only" {
		t.Fatalf("a pod with no CPU request cannot reduce CPU overload: %+v", result.Evictions[0])
	}
}

func TestPDBBlocksEvictionAndReportsReason(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "target", Allocatable: Resources{CPU: 10, Memory: 20}},
		},
		Pods: []Pod{
			makePod("default", "a", "over", 1, map[string]string{"app": "web"}),
			makePod("default", "b", "over", 1, map[string]string{"app": "web"}),
			makePod("default", "c", "over", 1, map[string]string{"app": "web"}),
			makePod("default", "d", "target", 1, map[string]string{"app": "web"}),
		},
		PodDisruptionBudgets: []PodDisruptionBudget{{
			Name:      "web-pdb",
			Namespace: "default",
			Selector: LabelSelector{
				MatchLabels: map[string]string{"app": "web"},
			},
			MinAvailablePercent: 100,
		}},
	}

	result, err := PlanLowNodeUtilization(cluster, lowConfig())
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 0 {
		t.Fatalf("PDB should block all evictions: %+v", result)
	}
	if len(result.Blocked) == 0 || !strings.Contains(result.Blocked[0].Reason, "PDB") {
		t.Fatalf("expected a PDB block reason: %+v", result.Blocked)
	}
}

func TestEvictionLimitsApplyAcrossStrategies(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "target", Allocatable: Resources{CPU: 100, Memory: 200}},
		},
		Pods: []Pod{
			makePod("default", "a", "over", 1, nil),
			makePod("default", "b", "over", 1, nil),
			makePod("default", "c", "over", 1, nil),
			makePod("default", "d", "over", 1, nil),
		},
	}
	config := Config{
		LowNodeUtilization: lowConfig(),
		StrategyOrder:      []Strategy{StrategyLowNodeUtilization},
		Limits:             EvictionLimits{MaxPerNode: 1},
	}
	result, err := Plan(cluster, config)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("per-node limit should cap the plan at one: %+v", result)
	}

	config.Limits = EvictionLimits{MaxPerNamespace: 1}
	result, err = Plan(cluster, config)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("per-namespace limit should cap the plan at one: %+v", result)
	}
}

func TestNodeTaintViolationsAndImmutablePodExemptions(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{
				Name:        "tainted",
				Allocatable: Resources{CPU: 10, Memory: 20},
				Taints:      []Taint{{Key: "dedicated", Effect: NoSchedule}},
			},
			{Name: "clean", Allocatable: Resources{CPU: 10, Memory: 20}},
		},
		Pods: []Pod{
			makePod("default", "ordinary", "tainted", 0, nil),
			makePod("default", "daemonset", "tainted", 0, nil),
			makePod("default", "mirror", "tainted", 0, nil),
			makePod("default", "local", "tainted", 0, nil),
			makePod("default", "critical", "tainted", 0, nil),
			makePod("default", "tolerating", "tainted", 0, nil),
		},
	}
	cluster.Pods[1].DaemonSet = true
	cluster.Pods[2].MirrorPod = true
	cluster.Pods[3].LocalStorage = true
	cluster.Pods[4].Priority = DefaultCriticalPriority
	cluster.Pods[5].Tolerations = []Toleration{{
		Key:      "dedicated",
		Operator: TolerationExists,
	}}

	result, err := PlanNodeTaintViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("expected exactly the ordinary pod to move: %+v", result)
	}
	if result.Evictions[0].PodName != "ordinary" || result.Evictions[0].TargetNode != "clean" {
		t.Fatalf("unexpected eviction: %+v", result.Evictions[0])
	}
}

func TestTaintPreflightSkipsUnschedulablePod(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{
				Name:        "tainted",
				Allocatable: Resources{CPU: 4, Memory: 8},
				Taints:      []Taint{{Key: "dedicated", Effect: NoSchedule}},
			},
			{Name: "full", Allocatable: Resources{CPU: 4, Memory: 8}},
		},
		Pods: []Pod{
			makePod("default", "a", "tainted", 0, nil),
			makePod("default", "f1", "full", 1, nil),
			makePod("default", "f2", "full", 1, nil),
			makePod("default", "f3", "full", 1, nil),
			makePod("default", "f4", "full", 1, nil),
		},
	}
	cluster.Pods[0].Requests.CPU = 2

	result, err := PlanNodeTaintViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 0 {
		t.Fatalf("pod has nowhere to land and must not be evicted: %+v", result)
	}
	if len(result.Blocked) == 0 || !strings.Contains(result.Blocked[0].Reason, "target") {
		t.Fatalf("expected a deadlock-preflight block: %+v", result.Blocked)
	}
}

func TestTopologySpreadEvictsMinimalPods(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
			{Name: "c", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "c"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "b1", "b", 0, map[string]string{"app": "web"}),
		},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector: LabelSelector{
				MatchLabels: map[string]string{"app": "web"},
			},
		}},
	}

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("expected the minimum one eviction to make skew <= 1: %+v", result)
	}
	for _, eviction := range result.Evictions {
		if eviction.PodName != "a1" && eviction.PodName != "a2" && eviction.PodName != "a3" {
			t.Fatalf("evicted from wrong domain: %+v", eviction)
		}
	}
}

func TestTopologySpreadRestoresMultipleOverfullDomains(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
			{Name: "c", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "c"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a4", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "b1", "b", 0, map[string]string{"app": "web"}),
			makePod("default", "b2", "b", 0, map[string]string{"app": "web"}),
			makePod("default", "b3", "b", 0, map[string]string{"app": "web"}),
			makePod("default", "b4", "b", 0, map[string]string{"app": "web"}),
			makePod("default", "c1", "c", 0, map[string]string{"app": "web"}),
		},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		}},
	}

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 2 {
		t.Fatalf("expected the minimum two moves to reach [3,3,3], got %d: %+v", len(result.Evictions), result)
	}
}

func TestTopologySpreadSkipsWhenNoDestinationCapacity(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 4, Memory: 8}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 4, Memory: 8}, Labels: map[string]string{"zone": "b"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "a4", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "b1", "b", 1, map[string]string{"app": "web"}),
		},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		}},
	}
	cluster.Pods[4].Requests.CPU = 4

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 0 {
		t.Fatalf("topology eviction must be blocked by destination capacity: %+v", result)
	}
}

func TestPDBHeadroomIsDecrementedForEachPlannedEviction(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a4", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a5", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a6", "a", 0, map[string]string{"app": "web"}),
		},
		PodDisruptionBudgets: []PodDisruptionBudget{{
			Name:         "web-pdb",
			Namespace:    "default",
			Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
			MinAvailable: 4,
		}},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		}},
	}

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 2 {
		t.Fatalf("PDB should permit exactly two evictions, got %d: %+v", len(result.Evictions), result)
	}
	if len(result.Blocked) == 0 || !strings.Contains(result.Blocked[len(result.Blocked)-1].Reason, "PDB") {
		t.Fatalf("the third eviction should be blocked by PDB headroom: %+v", result.Blocked)
	}
}

func TestOverlappingPDBsBothConstrainThePlan(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web", "tier": "frontend"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web", "tier": "frontend"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web", "tier": "frontend"}),
			makePod("default", "a4", "a", 0, map[string]string{"app": "web", "tier": "frontend"}),
		},
		PodDisruptionBudgets: []PodDisruptionBudget{
			{
				Name:         "app-pdb",
				Namespace:    "default",
				Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
				MinAvailable: 3,
			},
			{
				Name:      "tier-pdb",
				Namespace: "default",
				Selector: LabelSelector{MatchExpressions: []LabelSelectorRequirement{{
					Key:      "tier",
					Operator: LabelIn,
					Values:   []string{"frontend"},
				}}},
				MinAvailablePercent: 75,
			},
		},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		}},
	}

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("overlapping PDBs should jointly permit one eviction: %+v", result)
	}
}

func TestExplicitZeroMaxUnavailableBlocksAllDisruptions(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "target", Allocatable: Resources{CPU: 20, Memory: 40}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 1, map[string]string{"app": "web"}),
			makePod("default", "t1", "target", 1, map[string]string{"app": "web"}),
		},
		PodDisruptionBudgets: []PodDisruptionBudget{{
			Name:              "web-pdb",
			Namespace:         "default",
			Selector:          LabelSelector{MatchLabels: map[string]string{"app": "web"}},
			MaxUnavailableSet: true,
			MaxUnavailable:    0,
		}},
	}

	result, err := PlanLowNodeUtilization(cluster, lowConfig())
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 0 {
		t.Fatalf("MaxUnavailable=0 must block eviction: %+v", result)
	}
}

func TestPodLevelTopologySpreadConstraintAlias(t *testing.T) {
	constraint := TopologySpreadConstraint{
		MaxSkew:     1,
		TopologyKey: "zone",
		Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
	}
	cluster := Cluster{
		Nodes: []Node{
			{Name: "a", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "a"}},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "b1", "b", 0, map[string]string{"app": "web"}),
		},
	}
	for index := range cluster.Pods {
		cluster.Pods[index].TopologySpreadConstraints = []TopologySpreadConstraint{constraint}
	}

	result, err := PlanTopologySpreadViolations(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(result.Evictions) != 1 {
		t.Fatalf("pod-level constraint should remove the single excess pod: %+v", result)
	}
}

func TestStrategiesDoNotSelectTheSamePodTwice(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{
				Name:        "a",
				Allocatable: Resources{CPU: 100, Memory: 100},
				Labels:      map[string]string{"zone": "a"},
				Taints:      []Taint{{Key: "dedicated", Effect: NoSchedule}},
			},
			{Name: "b", Allocatable: Resources{CPU: 100, Memory: 100}, Labels: map[string]string{"zone": "b"}},
		},
		Pods: []Pod{
			makePod("default", "a1", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a2", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "a3", "a", 0, map[string]string{"app": "web"}),
			makePod("default", "b1", "b", 0, map[string]string{"app": "web"}),
		},
		TopologyConstraints: []TopologySpreadConstraint{{
			MaxSkew:     1,
			TopologyKey: "zone",
			Selector:    LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		}},
	}

	result, err := Plan(cluster, Config{
		NodeTaints:     NodeTaintConfig{Enabled: true},
		TopologySpread: TopologySpreadConfig{Enabled: true},
		StrategyOrder:  []Strategy{StrategyNodeTaints, StrategyTopologySpread},
	})
	if err != nil {
		t.Fatal(err)
	}
	seen := map[string]bool{}
	for _, eviction := range result.Evictions {
		key := eviction.Namespace + "/" + eviction.PodName
		if seen[key] {
			t.Fatalf("pod selected twice: %+v", result.Evictions)
		}
		seen[key] = true
	}
}

func TestPlannerCooldownPreventsImmediateRepeat(t *testing.T) {
	cluster := Cluster{
		Nodes: []Node{
			{Name: "over", Allocatable: Resources{CPU: 4, Memory: 8}},
			{Name: "target", Allocatable: Resources{CPU: 10, Memory: 20}},
		},
		Pods: []Pod{
			makePod("default", "a", "over", 1, nil),
			makePod("default", "b", "over", 1, nil),
			makePod("default", "c", "over", 1, nil),
			makePod("default", "d", "target", 1, nil),
		},
	}
	cluster.Pods[1].Critical = true
	cluster.Pods[2].Critical = true
	config := Config{
		LowNodeUtilization: lowConfig(),
		StrategyOrder:      []Strategy{StrategyLowNodeUtilization},
		CooldownCycles:     1,
	}
	planner := NewPlanner(config)

	first, err := planner.Plan(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(first.Evictions) != 1 {
		t.Fatalf("first cycle should select one pod: %+v", first)
	}

	second, err := planner.Plan(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(second.Evictions) != 0 {
		t.Fatalf("second cycle should be cooled down: %+v", second)
	}

	third, err := planner.Plan(cluster)
	if err != nil {
		t.Fatal(err)
	}
	if len(third.Evictions) != 1 {
		t.Fatalf("third cycle should be outside the cooldown window: %+v", third)
	}
}
