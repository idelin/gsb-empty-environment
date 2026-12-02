package affinity_test

import (
	"testing"

	"prescreen.local/ps-cff52e62a0"
)

// mixedBatchCluster builds a six-plus-one-node, three-zone cluster with two
// namespaces and pre-existing cache/db peers, then places a mixed batch of
// pods exercising required anti-affinity spread, required affinity co-location,
// cross-namespace namespace-selector scoping and preferred anti scoring.
func mixedBatchCluster() *affinity.Cluster {
	return &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("n1", "z1", "rack", "r1"),
			zoneNode("n2", "z1", "rack", "r2"),
			zoneNode("n3", "z2"),
			zoneNode("n4", "z2"),
			zoneNode("n5", "z3"),
			zoneNode("n6", "z3"),
			zoneNode("n7", "z4"),
		},
		Namespaces: []affinity.Namespace{
			{Name: "team-a", Labels: labelMap("team", "alpha")},
			{Name: "team-b", Labels: labelMap("team", "beta")},
		},
		Pods: []affinity.Pod{
			activePod("redis-a", "team-a", "n1", labelMap("app", "redis"), nil),
			activePod("db-a", "team-a", "n3", labelMap("app", "db", "role", "primary"), nil),
		},
	}
}

func webSpreadAffinity() *affinity.Affinity {
	return &affinity.Affinity{
		PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{webAntiTerm(nil)},
		},
		PodAffinity: &affinity.PodAffinity{
			PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{{
				Weight: 80,
				PodAffinityTerm: affinity.PodAffinityTerm{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "db")),
					TopologyKey:   "zone",
				},
			}},
		},
	}
}

// TestMixedBatchZeroViolationPlacement runs the full sequential placement and
// audits the resulting cluster: every hard rule (self and reverse, including
// cross-namespace scopes) must hold, and the deterministic decisions must
// spread the web fleet across zones.
func TestMixedBatchZeroViolationPlacement(t *testing.T) {
	cluster := mixedBatchCluster()
	batch := []affinity.Pod{
		{Name: "web-a", Namespace: "team-a", Labels: labelMap("app", "web"), Affinity: webSpreadAffinity()},
		{Name: "web-b", Namespace: "team-a", Labels: labelMap("app", "web"), Affinity: webSpreadAffinity()},
		{Name: "web-c", Namespace: "team-a", Labels: labelMap("app", "web"), Affinity: webSpreadAffinity()},
		{
			Name: "web-cross", Namespace: "team-b", Labels: labelMap("app", "web"),
			Affinity: &affinity.Affinity{
				PodAntiAffinity: &affinity.PodAntiAffinity{
					RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
						LabelSelector:     affinity.NewLabelSelector(labelMap("app", "web")),
						TopologyKey:       "zone",
						NamespaceSelector: affinity.NewLabelSelector(labelMap("team", "alpha")),
					}},
				},
			},
		},
		{
			Name: "cache-a", Namespace: "team-a", Labels: labelMap("app", "cache"),
			Affinity: &affinity.Affinity{
				PodAffinity: &affinity.PodAffinity{
					RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
						LabelSelector: affinity.NewLabelSelector(labelMap("app", "redis")),
						TopologyKey:   "zone",
					}},
				},
			},
		},
		{
			Name: "cache-b", Namespace: "team-a", Labels: labelMap("app", "cache"),
			Affinity: &affinity.Affinity{
				PodAffinity: &affinity.PodAffinity{
					RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
						LabelSelector: affinity.NewLabelSelector(labelMap("app", "redis")),
						TopologyKey:   "zone",
					}},
				},
			},
		},
		{
			Name: "stats", Namespace: "team-a", Labels: labelMap("app", "stats"),
			Affinity: &affinity.Affinity{
				PodAntiAffinity: &affinity.PodAntiAffinity{
					PreferredDuringSchedulingIgnoredDuringExecution: []affinity.WeightedPodAffinityTerm{{
						Weight: 100,
						PodAffinityTerm: affinity.PodAffinityTerm{
							LabelSelector: affinity.NewLabelSelector(labelMap("app", "web")),
							TopologyKey:   "zone",
						},
					}},
				},
			},
		},
	}

	plan, err := affinity.PlaceAll(cluster, batch)
	if err != nil {
		t.Fatalf("PlaceAll failed: %v", err)
	}
	if len(plan.Placements) != len(batch) {
		t.Fatalf("placements = %d, want %d", len(plan.Placements), len(batch))
	}

	byName := map[string]string{}
	for _, placement := range plan.Placements {
		byName[placement.PodName] = placement.Node
	}
	expected := map[string]string{
		"web-a":     "n3", // heavy db-affinity weight 80 pulls to z2 (db-a on n3), tie -> n3
		"web-b":     "n1", // z2 blocked by web-a; first feasible z1 node
		"web-c":     "n5", // z1/z2 blocked; first feasible z3 node
		"web-cross": "n7", // namespaceSelector scope team-a webs occupy z1..z3; z4 free
		"cache-a":   "n1", // required affinity to redis-a in z1; tie -> n1
		"cache-b":   "n1", // redis still in z1; tie -> n1
		"stats":     "n7", // preferred anti avoids team-a web zones; z4 has no in-scope web
	}
	for podName, wantNode := range expected {
		if byName[podName] != wantNode {
			t.Errorf("placement %s = %q, want %q (plan=%v)", podName, byName[podName], wantNode, byName)
		}
	}

	if violations := affinity.VerifyPlacement(cluster); len(violations) != 0 {
		for _, violation := range violations {
			t.Errorf("violation: %s", violation.Detail)
		}
		t.Fatalf("expected zero violations, got %d", len(violations))
	}

	// The web fleet with plain required zone anti-affinity must occupy
	// distinct zones for the team-a replicas.
	zoneOfNode := map[string]string{}
	for _, node := range cluster.Nodes {
		zoneOfNode[node.Name] = node.Labels["zone"]
	}
	webZones := map[string]bool{}
	for _, pod := range cluster.Pods {
		if pod.Namespace == "team-a" && pod.Labels["app"] == "web" {
			webZones[zoneOfNode[pod.Node]] = true
		}
	}
	if len(webZones) != 3 {
		t.Fatalf("team-a web replicas must span 3 distinct zones, got %v", webZones)
	}

	// Negative control: move web-c into web-a's zone and confirm the auditor
	// catches both the self anti conflict and the reverse breach.
	for index := range cluster.Pods {
		if cluster.Pods[index].Name == "web-c" {
			cluster.Pods[index].Node = "n3"
		}
	}
	violations := affinity.VerifyPlacement(cluster)
	kinds := map[affinity.ViolationKind]int{}
	for _, violation := range violations {
		kinds[violation.Kind]++
	}
	if kinds[affinity.ViolationAntiConflict] == 0 {
		t.Fatalf("expected self anti-conflict violations after moving web-c to n3, got %+v", violations)
	}
	if kinds[affinity.ViolationReverseAnti] == 0 {
		t.Fatalf("expected reverse anti violations after moving web-c to n3, got %+v", violations)
	}
}

// TestPlaceAllStopsOnFirstInfeasibleBatch verifies partial-plan reporting.
func TestPlaceAllStopsOnFirstInfeasibleBatch(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("n1", "z1")},
	}
	batch := []affinity.Pod{
		// The first pod is placed on the only node and carries app=x, so the
		// second pod's required anti-affinity selector has a real peer.
		{Name: "ok", Namespace: "default", Labels: labelMap("app", "x")},
		{
			Name: "blocked", Namespace: "default", Labels: labelMap("app", "x"),
			Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "x")),
					TopologyKey:   "zone",
				}},
			}},
		},
		{Name: "never", Namespace: "default"},
	}
	plan, err := affinity.PlaceAll(cluster, batch)
	if err == nil {
		t.Fatal("expected error for the infeasible second pod")
	}
	if plan == nil || len(plan.Placements) != 1 || plan.Placements[0].PodName != "ok" {
		t.Fatalf("expected partial plan with only ok placed, got %+v", plan)
	}
	if len(cluster.Pods) != 1 || cluster.Pods[0].Name != "ok" || cluster.Pods[0].Node != "n1" {
		t.Fatalf("cluster should contain exactly the placed ok pod on n1, got %+v", cluster.Pods)
	}
}
