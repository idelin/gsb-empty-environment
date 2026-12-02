package quota

import (
	"testing"

	"prescreen.local/ps-ce14ee4f3d/resource"
)

func ads(v int64) *int64 { return &v }

func TestLegacyScopeMatching(t *testing.T) {
	terminating := &resource.Pod{Spec: resource.PodSpec{ActiveDeadlineSeconds: ads(30)}}
	notTerminating := &resource.Pod{}
	bestEffort := &resource.Pod{Spec: resource.PodSpec{Containers: []resource.Container{{Name: "c"}}}}
	notBestEffort := &resource.Pod{Spec: resource.PodSpec{
		Containers: []resource.Container{{Name: "c", Resources: resource.ResourceRequirements{
			Requests: resource.ResourceList{resource.CPU: resource.MustParse("100m")}}}}},
	}

	cases := []struct {
		scope string
		pod   *resource.Pod
		want  bool
	}{
		{ScopeTerminating, terminating, true},
		{ScopeTerminating, notTerminating, false},
		{ScopeNotTerminating, terminating, false},
		{ScopeNotTerminating, notTerminating, true},
		{ScopeBestEffort, bestEffort, true},
		{ScopeBestEffort, notBestEffort, false},
		{ScopeNotBestEffort, bestEffort, false},
		{ScopeNotBestEffort, notBestEffort, true},
	}
	for _, tc := range cases {
		q := ResourceQuota{Name: "q", Scopes: []string{tc.scope}}
		got, err := Matches(q, tc.pod)
		if err != nil {
			t.Fatalf("scope %s error: %v", tc.scope, err)
		}
		if got != tc.want {
			t.Errorf("scope %s = %v, want %v", tc.scope, got, tc.want)
		}
	}
}

func TestPriorityClassSelector(t *testing.T) {
	pod := &resource.Pod{Spec: resource.PodSpec{PriorityClassName: "high"}}
	in := ResourceQuota{Name: "q", Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
		{ScopeName: ScopePriorityClass, Operator: OpIn, Values: []string{"high", "critical"}},
	}}}
	if ok, err := Matches(in, pod); err != nil || !ok {
		t.Fatalf("In high/critical should match: ok=%v err=%v", ok, err)
	}
	notIn := ResourceQuota{Name: "q", Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
		{ScopeName: ScopePriorityClass, Operator: OpNotIn, Values: []string{"low"}},
	}}}
	if ok, _ := Matches(notIn, pod); !ok {
		t.Fatal("NotIn low should match high pod")
	}
	exists := ResourceQuota{Name: "q", Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
		{ScopeName: ScopePriorityClass, Operator: OpExists},
	}}}
	if ok, _ := Matches(exists, pod); !ok {
		t.Fatal("Exists should match pod with priority class")
	}
	noPC := &resource.Pod{}
	if ok, _ := Matches(exists, noPC); ok {
		t.Fatal("Exists must not match pod without priority class")
	}
	doesNotExist := ResourceQuota{Name: "q", Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
		{ScopeName: ScopePriorityClass, Operator: OpDoesNotExist},
	}}}
	if ok, _ := Matches(doesNotExist, noPC); !ok {
		t.Fatal("DoesNotExist should match pod without priority class")
	}
}

func TestSelectorConjunctionAndUnconstrained(t *testing.T) {
	pod := &resource.Pod{Spec: resource.PodSpec{
		PriorityClassName: "high",
		Containers: []resource.Container{{Name: "c", Resources: resource.ResourceRequirements{
			Requests: resource.ResourceList{resource.CPU: resource.MustParse("1")}}}},
	}}
	q := ResourceQuota{
		Name:   "q",
		Scopes: []string{ScopeNotTerminating, ScopeNotBestEffort},
		Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
			{ScopeName: ScopePriorityClass, Operator: OpIn, Values: []string{"high"}},
		}},
	}
	if ok, err := Matches(q, pod); err != nil || !ok {
		t.Fatalf("conjunctive selector should match: ok=%v err=%v", ok, err)
	}
	q.Scopes = []string{ScopeTerminating}
	if ok, _ := Matches(q, pod); ok {
		t.Fatal("one failing conjunction term must fail the match")
	}
	plain := ResourceQuota{Name: "plain"}
	if ok, err := Matches(plain, pod); err != nil || !ok {
		t.Fatalf("unconstrained quota must match every pod: ok=%v err=%v", ok, err)
	}
}

func TestInvalidSelector(t *testing.T) {
	bad := ResourceQuota{Name: "q", Selector: &ScopeSelector{MatchExpressions: []ScopeSelectorRequirement{
		{ScopeName: ScopePriorityClass, Operator: OpIn},
	}}}
	if _, err := Matches(bad, &resource.Pod{}); err == nil {
		t.Fatal("In without values must be invalid")
	}
	legacyPC := ResourceQuota{Name: "q", Scopes: []string{ScopePriorityClass}}
	if _, err := Matches(legacyPC, &resource.Pod{}); err == nil {
		t.Fatal("legacy PriorityClass scope must be rejected")
	}
}
