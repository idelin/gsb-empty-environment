package affinity_test

import "testing"

import "prescreen.local/ps-cff52e62a0"

// TestMissingTopologyKeyNode verifies that a node without the term's
// topologyKey can never satisfy a required term (affinity or anti-affinity),
// while topology-correct nodes are evaluated by peer presence.
func TestMissingTopologyKeyNode(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("az1-node", "az1"),
			zoneNode("az2-node", "az2"),
			{Name: "bare-node", Labels: labelMap("role", "worker")},
		},
		Pods: []affinity.Pod{
			activePod("db-primary", "default", "az1-node",
				labelMap("app", "db", "role", "primary"), nil),
		},
	}
	sched := affinity.NewScheduler(cluster)

	replica := &affinity.Pod{
		Name:      "db-replica",
		Namespace: "default",
		Labels:    labelMap("app", "db", "role", "replica"),
		Affinity: &affinity.Affinity{
			PodAffinity: &affinity.PodAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "db", "role", "primary")),
					TopologyKey:   "zone",
				}},
			},
		},
	}

	bare := assertEligible(t, sched, replica, "bare-node", false)
	if !hasRejection(bare, affinity.ReasonMissingTopologyKey, "") {
		t.Fatalf("bare-node must report missing topology key, got %+v", bare.Rejections)
	}
	assertEligible(t, sched, replica, "az1-node", true)
	az2 := assertEligible(t, sched, replica, "az2-node", false)
	if !hasRejection(az2, affinity.ReasonRequiredAffinityUnsatisfied, "") {
		t.Fatalf("az2 has no primary in its zone; expected affinity unsatisfied, got %+v", az2.Rejections)
	}

	placement, err := sched.Schedule(replica)
	if err != nil {
		t.Fatalf("Schedule replica: %v", err)
	}
	if placement.Node != "az1-node" {
		t.Fatalf("expected affinity placement on az1-node, got %s", placement.Node)
	}

	// Required anti-affinity against an unrelated selector: keyless node is
	// still rejected because the topology domain is undefined.
	anti := &affinity.Pod{
		Name:      "cache",
		Namespace: "default",
		Labels:    labelMap("app", "cache"),
		Affinity: &affinity.Affinity{
			PodAntiAffinity: &affinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
					LabelSelector: affinity.NewLabelSelector(labelMap("app", "cache")),
					TopologyKey:   "zone",
				}},
			},
		},
	}
	bareAnti := assertEligible(t, sched, anti, "bare-node", false)
	if !hasRejection(bareAnti, affinity.ReasonMissingTopologyKey, "") {
		t.Fatalf("required anti-affinity must also reject keyless node, got %+v", bareAnti.Rejections)
	}
	assertEligible(t, sched, anti, "az1-node", true)
	assertEligible(t, sched, anti, "az2-node", true)
}

// TestUnknownNodeAndNilPod covers defensive Filter inputs.
func TestUnknownNodeAndNilPod(t *testing.T) {
	sched := affinity.NewScheduler(&affinity.Cluster{Nodes: []affinity.Node{zoneNode("n1", "z1")}})
	result := sched.Filter(&affinity.Pod{Name: "p"}, "ghost-node")
	if result.Eligible || !hasRejection(result, affinity.ReasonUnknownNode, "") {
		t.Fatalf("unknown node result = %+v", result)
	}
	nilResult := sched.Filter(nil, "n1")
	if nilResult.Eligible || !hasRejection(nilResult, affinity.ReasonNilPod, "") {
		t.Fatalf("nil pod result = %+v", nilResult)
	}
	if _, err := sched.Schedule(nil); err == nil {
		t.Fatal("Schedule(nil) must return an error")
	}
}
