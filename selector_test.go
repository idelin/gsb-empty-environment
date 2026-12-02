package affinity_test

import "testing"

import "prescreen.local/ps-cff52e62a0"

// TestLabelSelectorOperators tables the stdlib selector semantics.
func TestLabelSelectorOperators(t *testing.T) {
	selector := &affinity.LabelSelector{
		MatchLabels: map[string]string{"team": "core"},
		MatchExpressions: []affinity.LabelSelectorRequirement{
			{Key: "tier", Operator: affinity.LabelSelectorOpIn, Values: []string{"gold", "silver"}},
			{Key: "retired", Operator: affinity.LabelSelectorOpDoesNotExist},
			{Key: "zone", Operator: affinity.LabelSelectorOpNotIn, Values: []string{"z9"}},
			{Key: "capacity", Operator: affinity.LabelSelectorOpExists},
		},
	}
	cases := []struct {
		name   string
		labels map[string]string
		want   bool
	}{
		{"full match", labelMap("team", "core", "tier", "gold", "zone", "z1", "capacity", "yes"), true},
		{"match labels mismatch", labelMap("team", "other", "tier", "gold", "capacity", "yes"), false},
		{"In rejects value", labelMap("team", "core", "tier", "bronze", "capacity", "yes"), false},
		{"DoesNotExist rejects present key", labelMap("team", "core", "tier", "gold", "retired", "x", "capacity", "yes"), false},
		{"NotIn rejects listed value", labelMap("team", "core", "tier", "gold", "zone", "z9", "capacity", "yes"), false},
		{"NotIn accepts unlisted value", labelMap("team", "core", "tier", "silver", "zone", "z2", "capacity", "yes"), true},
		{"Exists rejects missing key", labelMap("team", "core", "tier", "gold", "zone", "z1"), false},
		{"absent NotIn key is satisfied", labelMap("team", "core", "tier", "gold", "capacity", "yes"), true},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := affinity.MatchesSelector(selector, tc.labels); got != tc.want {
				t.Errorf("MatchesSelector = %v, want %v", got, tc.want)
			}
		})
	}

	if !affinity.MatchesSelector(nil, nil) {
		t.Fatal("nil selector must match nil labels")
	}
}

// TestNamespaceScopeDefault verifies the exported scope resolver directly.
func TestNamespaceScopeDefault(t *testing.T) {
	sched := affinity.NewScheduler(&affinity.Cluster{
		Namespaces: []affinity.Namespace{{Name: "ns-x", Labels: labelMap("a", "b")}},
	})
	scope := sched.NamespaceScope(affinity.PodAffinityTerm{}, "owner-ns")
	if !scope["owner-ns"] || len(scope) != 1 {
		t.Fatalf("empty term must default to owner namespace, got %v", scope)
	}
	combined := sched.NamespaceScope(affinity.PodAffinityTerm{
		Namespaces:        []string{"static"},
		NamespaceSelector: affinity.NewLabelSelector(labelMap("a", "b")),
	}, "owner-ns")
	if !combined["static"] || !combined["ns-x"] || combined["owner-ns"] {
		t.Fatalf("scope must be static list union selector matches without owner fallback, got %v", combined)
	}
}
