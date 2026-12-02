package affinity_test

import "testing"

import "prescreen.local/ps-cff52e62a0"

// crossNamespaceCluster builds four zones with pay pods in three different
// namespaces carrying distinct namespace labels.
func crossNamespaceCluster() *affinity.Cluster {
	return &affinity.Cluster{
		Nodes: []affinity.Node{
			zoneNode("n-z1", "z1"),
			zoneNode("n-z2", "z2"),
			zoneNode("n-z3", "z3"),
			zoneNode("n-z4", "z4"),
		},
		Namespaces: []affinity.Namespace{
			{Name: "ns-a", Labels: labelMap("team", "payments", "tier", "prod")},
			{Name: "ns-b", Labels: labelMap("team", "payments")},
			{Name: "ns-c", Labels: labelMap("team", "platform")},
		},
		Pods: []affinity.Pod{
			activePod("pay-a", "ns-a", "n-z1", labelMap("app", "pay"), nil),
			activePod("pay-b", "ns-b", "n-z2", labelMap("app", "pay"), nil),
			activePod("pay-c", "ns-c", "n-z3", labelMap("app", "pay"), nil),
		},
	}
}

// TestNamespaceSelectorUnionCrossNamespace verifies that Namespaces and
// NamespaceSelector are unioned and that the selector reaches pods in other
// namespaces (cross-namespace matching).
func TestNamespaceSelectorUnionCrossNamespace(t *testing.T) {
	cluster := crossNamespaceCluster()
	sched := affinity.NewScheduler(cluster)
	incoming := &affinity.Pod{
		Name: "pay-new", Namespace: "ns-a", Labels: labelMap("app", "pay"),
		Affinity: &affinity.Affinity{
			PodAntiAffinity: &affinity.PodAntiAffinity{
				RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
					LabelSelector:     affinity.NewLabelSelector(labelMap("app", "pay")),
					TopologyKey:       "zone",
					Namespaces:        []string{"ns-a"},
					NamespaceSelector: affinity.NewLabelSelector(labelMap("team", "payments")),
				}},
			},
		},
	}

	// ns-a is in the static list and selected by the namespace selector.
	z1 := assertEligible(t, sched, incoming, "n-z1", false)
	if !hasRejection(z1, affinity.ReasonRequiredAntiAffinityConflict, "") {
		t.Fatalf("z1 must conflict with pay-a in ns-a, got %+v", z1.Rejections)
	}
	// ns-b is reached only through the namespace selector (cross-namespace).
	z2 := assertEligible(t, sched, incoming, "n-z2", false)
	if !hasRejection(z2, affinity.ReasonRequiredAntiAffinityConflict, "") {
		t.Fatalf("z2 must conflict with pay-b in ns-b via namespaceSelector, got %+v", z2.Rejections)
	}
	// ns-c belongs to team=platform and is outside the union scope.
	assertEligible(t, sched, incoming, "n-z3", true)
	assertEligible(t, sched, incoming, "n-z4", true)

	placement, err := sched.Schedule(incoming)
	if err != nil {
		t.Fatalf("Schedule: %v", err)
	}
	if placement.Node != "n-z3" {
		t.Fatalf("expected first eligible node n-z3 (ns-c zone out of scope), got %s", placement.Node)
	}

	// Expression-based namespace selector behaves identically to MatchLabels.
	exprPod := &affinity.Pod{
		Name: "pay-expr", Namespace: "ns-a", Labels: labelMap("app", "pay"),
		Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
				LabelSelector: affinity.NewLabelSelector(labelMap("app", "pay")),
				TopologyKey:   "zone",
				NamespaceSelector: &affinity.LabelSelector{MatchExpressions: []affinity.LabelSelectorRequirement{
					{Key: "team", Operator: affinity.LabelSelectorOpIn, Values: []string{"payments"}},
				}},
			}},
		}},
	}
	if result := sched.Filter(exprPod, "n-z2"); result.Eligible {
		t.Fatalf("expression namespace selector must select ns-b and block z2: %+v", result.Rejections)
	}
}

// TestExplicitNamespacesAndDefaultScope checks the static Namespaces list and
// the implicit owner-namespace default when no scope field is set.
func TestExplicitNamespacesAndDefaultScope(t *testing.T) {
	cluster := crossNamespaceCluster()
	sched := affinity.NewScheduler(cluster)

	explicit := &affinity.Pod{
		Name: "pay-explicit", Namespace: "ns-a", Labels: labelMap("app", "pay"),
		Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
				LabelSelector: affinity.NewLabelSelector(labelMap("app", "pay")),
				TopologyKey:   "zone",
				Namespaces:    []string{"ns-b", "ns-c"},
			}},
		}},
	}
	assertEligible(t, sched, explicit, "n-z1", true)  // pay-a in ns-a is out of list
	assertEligible(t, sched, explicit, "n-z2", false) // pay-b in ns-b
	assertEligible(t, sched, explicit, "n-z3", false) // pay-c in ns-c
	placement, err := sched.Schedule(explicit)
	if err != nil {
		t.Fatalf("Schedule explicit: %v", err)
	}
	if placement.Node != "n-z1" {
		t.Fatalf("expected n-z1 as first feasible for explicit scope, got %s", placement.Node)
	}

	ownOnly := &affinity.Pod{
		Name: "pay-own", Namespace: "ns-a", Labels: labelMap("app", "pay"),
		Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
				LabelSelector: affinity.NewLabelSelector(labelMap("app", "pay")),
				TopologyKey:   "zone",
			}},
		}},
	}
	assertEligible(t, sched, ownOnly, "n-z1", false) // pay-a shares owner namespace
	assertEligible(t, sched, ownOnly, "n-z2", true)  // ns-b not in default scope
	assertEligible(t, sched, ownOnly, "n-z3", true)
	placement, err = sched.Schedule(ownOnly)
	if err != nil {
		t.Fatalf("Schedule default scope: %v", err)
	}
	if placement.Node != "n-z2" {
		t.Fatalf("expected n-z2 as first feasible under owner-namespace default, got %s", placement.Node)
	}

	// A non-nil empty NamespaceSelector selects every registered namespace.
	allNamespaces := &affinity.Pod{
		Name: "pay-all", Namespace: "ns-a", Labels: labelMap("app", "pay"),
		Affinity: &affinity.Affinity{PodAntiAffinity: &affinity.PodAntiAffinity{
			RequiredDuringSchedulingIgnoredDuringExecution: []affinity.PodAffinityTerm{{
				LabelSelector:     affinity.NewLabelSelector(labelMap("app", "pay")),
				TopologyKey:       "zone",
				NamespaceSelector: &affinity.LabelSelector{},
			}},
		}},
	}
	for _, node := range []string{"n-z1", "n-z2", "n-z3"} {
		assertEligible(t, sched, allNamespaces, node, false)
	}
	assertEligible(t, sched, allNamespaces, "n-z4", true)
	placement, err = sched.Schedule(allNamespaces)
	if err != nil {
		t.Fatalf("Schedule all-namespaces selector: %v", err)
	}
	if placement.Node != "n-z4" {
		t.Fatalf("expected only empty-zone n-z4, got %s", placement.Node)
	}
}
