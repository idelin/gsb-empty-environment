package selectorindex_test

import (
	"testing"

	"prescreen.local/ps-de41e7bc96/selectorindex"
)

func TestParseFieldSelector(t *testing.T) {
	t.Parallel()

	selector, err := selectorindex.ParseFieldSelector("status.phase=Running,spec.nodeName!=node-1,metadata.namespace==default")
	if err != nil {
		t.Fatalf("ParseFieldSelector() error = %v", err)
	}
	if len(selector.Requirements) != 3 {
		t.Fatalf("requirements = %d, want 3", len(selector.Requirements))
	}

	first := selector.Requirements[0]
	if first.Path != "status.phase" || len(first.Segments) != 2 || first.Operator != selectorindex.FieldOpEqual || first.Value != "Running" {
		t.Fatalf("unexpected first requirement: %#v", first)
	}
	second := selector.Requirements[1]
	if second.Path != "spec.nodeName" || second.Operator != selectorindex.FieldOpNotEqual || second.Value != "node-1" {
		t.Fatalf("unexpected second requirement: %#v", second)
	}
	third := selector.Requirements[2]
	if third.Operator != selectorindex.FieldOpDoubleEqual || third.Value != "default" {
		t.Fatalf("unexpected third requirement: %#v", third)
	}

	for _, expression := range []string{"status..phase=Running", "status.phase", "status.phase?", "=Running", "status.phase=Running,", "status.phase in (Running)"} {
		if _, err := selectorindex.ParseFieldSelector(expression); err == nil {
			t.Errorf("ParseFieldSelector(%q) expected error", expression)
		}
	}
}

func TestFieldSelectorFlatEvaluation(t *testing.T) {
	t.Parallel()

	selector := selectorindex.MustParseSelector("", "status.phase=Running,spec.nodeName!=node-1")
	fields := map[string]string{
		"status.phase":  "Running",
		"spec.nodeName": "node-2",
		"metadata.name": "pod-1",
	}
	if !selector.Matches(map[string]string{}, fields) {
		t.Fatal("expected matching flat field values")
	}

	cases := []struct {
		name   string
		fields map[string]string
		want   bool
	}{
		{name: "running on other node", fields: map[string]string{"status.phase": "Running", "spec.nodeName": "node-2"}, want: true},
		{name: "wrong phase", fields: map[string]string{"status.phase": "Pending", "spec.nodeName": "node-2"}, want: false},
		{name: "excluded node", fields: map[string]string{"status.phase": "Running", "spec.nodeName": "node-1"}, want: false},
		{name: "missing inequality path", fields: map[string]string{"status.phase": "Running"}, want: true},
		{name: "missing equality path", fields: map[string]string{"spec.nodeName": "node-2"}, want: false},
	}
	for _, tt := range cases {
		t.Run(tt.name, func(t *testing.T) {
			t.Parallel()
			if got := selector.Field.Matches(tt.fields); got != tt.want {
				t.Fatalf("Matches() = %v, want %v", got, tt.want)
			}
		})
	}
}

type fieldTestStatus struct {
	Phase string `json:"phase"`
}

type fieldTestSpec struct {
	NodeName string `json:"nodeName"`
}

type fieldTestPod struct {
	Status fieldTestStatus `json:"status"`
	Spec   fieldTestSpec   `json:"spec"`
}

func TestFieldSelectorNestedStructAndMap(t *testing.T) {
	t.Parallel()

	selector := selectorindex.MustParseSelector("", "status.phase=Running,spec.nodeName!=node-1")
	pod := fieldTestPod{
		Status: fieldTestStatus{Phase: "Running"},
		Spec:   fieldTestSpec{NodeName: "node-2"},
	}
	if !selector.MatchesObject(&selectorindex.Object{ID: "pod", Fields: pod}) {
		t.Fatal("typed nested struct should resolve JSON dotted paths")
	}

	nestedMap := map[string]any{
		"status": map[string]any{"phase": "Failed"},
		"spec":   map[string]string{"nodeName": "node-2"},
	}
	if selector.MatchesObject(&selectorindex.Object{ID: "pod", Fields: nestedMap}) {
		t.Fatal("Failed phase should not match")
	}

	dottedMap := map[string]string{
		"status.phase":  "Running",
		"spec.nodeName": "node-1",
	}
	if selector.MatchesObject(&selectorindex.Object{ID: "pod", Fields: dottedMap}) {
		t.Fatal("node-1 must be excluded by != condition")
	}

	value, ok := selectorindex.ResolveFieldPath(pod, "status.phase")
	if !ok || value != "Running" {
		t.Fatalf("ResolveFieldPath(status.phase) = %q,%v", value, ok)
	}
}
