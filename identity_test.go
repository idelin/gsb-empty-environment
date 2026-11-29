package cilium

import "testing"

func TestIdentityAllocationIsStableAndReclaimable(t *testing.T) {
	allocator := NewIdentityAllocator()
	web := NewLabelSet("app=web", "tier=frontend")
	webReordered := NewLabelSet("tier=frontend", "app=web")

	first, err := allocator.Allocate(web)
	if err != nil {
		t.Fatalf("Allocate: %v", err)
	}
	second, err := allocator.Allocate(webReordered)
	if err != nil {
		t.Fatalf("Allocate reordered: %v", err)
	}
	if first != second {
		t.Fatalf("same labels produced different identities: %d != %d", first, second)
	}
	if first < FirstAllocatableIdentity || first > MaxIdentity {
		t.Fatalf("identity %d outside allocatable 24-bit range", first)
	}
	if refs := allocator.RefCount(first); refs != 2 {
		t.Fatalf("expected two references, got %d", refs)
	}

	other, err := allocator.Allocate(NewLabelSet("app=api"))
	if err != nil {
		t.Fatalf("Allocate other: %v", err)
	}
	if other == first {
		t.Fatal("different labels produced the same identity")
	}

	if err := allocator.Release(first); err != nil {
		t.Fatalf("Release: %v", err)
	}
	if refs := allocator.RefCount(first); refs != 1 {
		t.Fatalf("expected one remaining reference, got %d", refs)
	}
	if err := allocator.Release(first); err != nil {
		t.Fatalf("Release final: %v", err)
	}
	if _, ok := allocator.Labels(first); ok {
		t.Fatal("reclaimed identity is still present")
	}

	reused, err := allocator.Allocate(NewLabelSet("app=worker"))
	if err != nil {
		t.Fatalf("Allocate after reclaim: %v", err)
	}
	if reused != first {
		t.Fatalf("expected reclaimed identity %d to be reused, got %d", first, reused)
	}
}

func TestEnsureDoesNotTakeReferenceAndCanBeReleased(t *testing.T) {
	allocator := NewIdentityAllocator()
	id, err := allocator.Ensure(CIDRLabels("10.0.0.0/8"))
	if err != nil {
		t.Fatalf("Ensure: %v", err)
	}
	if refs := allocator.RefCount(id); refs != 0 {
		t.Fatalf("Ensure should not take a reference, got %d", refs)
	}
	if err := allocator.Release(id); err != nil {
		t.Fatalf("Release: %v", err)
	}
	if allocator.Len() != 0 {
		t.Fatalf("expected empty allocator, got %d identities", allocator.Len())
	}
}

func TestLabelSelectorOperators(t *testing.T) {
	labels := NewLabelSet("app=web", "tier=frontend", "debug")
	selector := LabelSelector{
		MatchLabels: map[string]string{"app": "web"},
		MatchExpressions: []LabelRequirement{
			{Key: "tier", Operator: MatchIn, Values: []string{"frontend", "edge"}},
			{Key: "debug", Operator: MatchExists},
			{Key: "deprecated", Operator: MatchDoesNotExist},
			{Key: "env", Operator: MatchNotIn, Values: []string{"prod"}},
		},
	}
	if !selector.Matches(labels) {
		t.Fatal("selector should match")
	}
	if selector.Matches(NewLabelSet("app=web", "tier=backend", "debug")) {
		t.Fatal("selector should not match a different tier")
	}
	if (LabelSelector{}).Empty() != true {
		t.Fatal("zero selector should be empty")
	}
}

func TestIdentityAllocatorHonors24BitLimit(t *testing.T) {
	allocator := NewIdentityAllocator()
	allocator.next = MaxIdentity
	last, err := allocator.Allocate(NewLabelSet("app=last"))
	if err != nil {
		t.Fatalf("Allocate at max: %v", err)
	}
	if last != MaxIdentity {
		t.Fatalf("identity = %d, want %d", last, MaxIdentity)
	}
	if _, err := allocator.Allocate(NewLabelSet("app=overflow")); err != ErrIdentityExhausted {
		t.Fatalf("overflow error = %v, want %v", err, ErrIdentityExhausted)
	}
}

func TestReclaimUnreferencedIsSelective(t *testing.T) {
	allocator := NewIdentityAllocator()
	live, err := allocator.Allocate(NewLabelSet("app=live"))
	if err != nil {
		t.Fatalf("Allocate: %v", err)
	}
	_, err = allocator.Ensure(CIDRLabels("10.0.0.0/8"))
	if err != nil {
		t.Fatalf("Ensure: %v", err)
	}
	stale, err := allocator.Ensure(CIDRLabels("192.0.2.0/24"))
	if err != nil {
		t.Fatalf("Ensure: %v", err)
	}
	if reclaimed := allocator.ReclaimUnreferenced(func(labels LabelSet) bool {
		return labels["reserved:cidr"] == "192.0.2.0/24"
	}); reclaimed != 1 {
		t.Fatalf("reclaimed = %d, want 1", reclaimed)
	}
	if _, ok := allocator.Labels(stale); ok {
		t.Fatal("stale CIDR identity was not reclaimed")
	}
	if _, ok := allocator.Labels(live); !ok {
		t.Fatal("referenced identity was reclaimed")
	}
	if _, ok := allocator.Lookup(CIDRLabels("10.0.0.0/8")); !ok {
		t.Fatal("unmatched CIDR identity was reclaimed")
	}
}
