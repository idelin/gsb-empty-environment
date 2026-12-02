package affinity_test

import (
	"errors"
	"testing"

	"prescreen.local/ps-cff52e62a0"
)

// TestBidirectionalAntiAffinityTrap reproduces the symmetry trap: an existing
// pod on node-a declares a required anti-affinity rule selecting app=web,
// while the incoming app=web pod declares no rule at all. A one-directional
// checker would happily place the new pod on node-a and collide with the
// existing replica. The bidirectional filter must reject node-a via the
// reverse rule and route the pod to another zone; the final audit must report
// zero violations, while a manual bad placement must be caught.
func TestBidirectionalAntiAffinityTrap(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("node-a", "z1", "role", "worker"),
			zoneNode("node-b", "z2"),
			zoneNode("node-c", "z3"),
		},
		Namespaces: []affinity.Namespace{
			{Name: "default", Labels: labelMap("env", "prod")},
		},
		Pods: []affinity.Pod{
			activePod("web-guard", "default", "node-a",
				labelMap("app", "web", "version", "v1"),
				&affinity.Affinity{
					PodAntiAffinity: &affinity.PodAntiAffinity{
						RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{
							webAntiTerm(nil),
						},
					},
				}),
		},
	}
	sched := affinity.NewScheduler(cluster)
	incoming := &affinity.Pod{
		Name:      "web-new",
		Namespace: "default",
		Labels:    labelMap("app", "web", "version", "v2"),
	}
	if incoming.Affinity != nil {
		t.Fatal("trap setup requires the incoming pod to declare no affinity")
	}

	nodeAResult := assertEligible(t, sched, incoming, "node-a", false)
	if !hasRejection(nodeAResult, affinity.ReasonReverseAntiAffinityConflict, "default/web-guard") {
		t.Fatalf("node-a must be rejected by the reverse anti-affinity rule of default/web-guard, got %+v", nodeAResult.Rejections)
	}
	if rejection := nodeAResult.Rejections[0]; rejection.Direction != affinity.DirectionReverse {
		t.Fatalf("expected reverse-direction rejection, got %+v", rejection)
	}

	assertEligible(t, sched, incoming, "node-b", true)
	assertEligible(t, sched, incoming, "node-c", true)

	placement, err := sched.Schedule(incoming)
	if err != nil {
		t.Fatalf("Schedule returned error: %v", err)
	}
	if placement.Node != "node-b" {
		t.Fatalf("expected deterministic first feasible node node-b, got %s (score %d)", placement.Node, placement.Score)
	}

	cluster.AddPod(activePod("web-new", "default", placement.Node, incoming.Labels, nil))
	if violations := affinity.VerifyPlacement(cluster); len(violations) != 0 {
		t.Fatalf("expected zero violations after trap-safe placement, got %v", violations)
	}

	// Negative control: force the new pod onto the guarded node and verify the
	// independent auditor detects the symmetric breach.
	for index := range cluster.Pods {
		if cluster.Pods[index].Name == "web-new" {
			cluster.Pods[index].Node = "node-a"
		}
	}
	violations := affinity.VerifyPlacement(cluster)
	if len(violations) == 0 {
		t.Fatal("Verify must flag the deliberately colliding placement")
	}
	foundReverse := false
	for _, violation := range violations {
		if violation.Kind == affinity.ViolationReverseAnti && violation.RuleOwner == "default/web-guard" {
			foundReverse = true
		}
	}
	if !foundReverse {
		t.Fatalf("expected a reverse-anti violation against default/web-guard, got %+v", violations)
	}
}

// TestNoFeasibleNodeError verifies the typed error returned when every node
// violates a required rule.
func TestNoFeasibleNodeError(t *testing.T) {
	cluster := &affinity.Cluster{
		Nodes: []affinity.Node{zoneNode("only-node", "z1")},
		Pods: []affinity.Pod{
			activePod("occupant", "default", "only-node", labelMap("app", "x"),
				&affinity.Affinity{
					PodAntiAffinity: &affinity.PodAntiAffinity{
						RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{
							webAntiTerm(func(term *affinity.PodAffinityTerm) {
								term.LabelSelector = affinity.NewLabelSelector(labelMap("app", "x"))
							}),
						},
					},
				}),
		},
	}
	sched := affinity.NewScheduler(cluster)
	duplicate := &affinity.Pod{
		Name: "duplicate", Namespace: "default", Labels: labelMap("app", "x"),
		Affinity: &affinity.Affinity{
			PodAntiAffinity: &affinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{
					{
						LabelSelector: affinity.NewLabelSelector(labelMap("app", "x")),
						TopologyKey:   "zone",
					},
				},
			},
		},
	}
	result := sched.Filter(duplicate, "only-node")
	if result.Eligible {
		t.Fatal("the single node must be rejected for the duplicate")
	}
	if !hasRejection(result, affinity.ReasonRequiredAntiAffinityConflict, "") ||
		!hasRejection(result, affinity.ReasonReverseAntiAffinityConflict, "default/occupant") {
		t.Fatalf("expected both self and reverse anti rejections, got %+v", result.Rejections)
	}

	_, err := sched.Schedule(duplicate)
	var noFeasible *affinity.NoFeasibleNodeError
	if !errors.As(err, &noFeasible) {
		t.Fatalf("expected *NoFeasibleNodeError, got %T: %v", err, err)
	}
}
