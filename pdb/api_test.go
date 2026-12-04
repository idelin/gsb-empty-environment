package pdb

import (
	"errors"
	"testing"
	"time"
)

func TestIntOrStringIsPercent(t *testing.T) {
	if !FromString("50%").IsPercent() {
		t.Fatal("50% should be detected as percent")
	}
	if FromInt(50).IsPercent() {
		t.Fatal("integer value must not report as percent")
	}
	if FromString("50").IsPercent() {
		t.Fatal("bare numeric string must not report as percent")
	}
}

func TestUpsertPDBValidationAndReplacement(t *testing.T) {
	mgr := NewManager()
	bad := PodDisruptionBudgetSpec{
		Name:         "bad",
		Namespace:    testNS,
		MinAvailable: minAvail(FromString("120%")),
	}
	if err := mgr.UpsertPDB(bad); !errors.Is(err, ErrInvalidSpec) {
		t.Fatalf("want ErrInvalidSpec, got %v", err)
	}

	good := PodDisruptionBudgetSpec{
		Name:         "good",
		Namespace:    testNS,
		MinAvailable: minAvail(FromInt(1)),
	}
	if err := mgr.UpsertPDB(good); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	good.ResourceVersion = "rv-2"
	if err := mgr.UpsertPDB(good); err != nil {
		t.Fatalf("UpsertPDB replacement: %v", err)
	}
	status, err := mgr.Status(testNS, "good")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if status.ResourceVersion != "rv-2" {
		t.Fatalf("ResourceVersion = %q, want rv-2", status.ResourceVersion)
	}

	mgr.DeletePDB(testNS, "good")
	if _, err := mgr.Status(testNS, "good"); err == nil {
		t.Fatal("Status after DeletePDB must fail")
	}
}

func TestListPodsAndNilUpsert(t *testing.T) {
	mgr := NewManager()
	mgr.UpsertPod(nil)
	mgr.UpsertPod(readyPod(uid(1), name(1), true))
	mgr.UpsertPod(readyPod(uid(0), name(0), false))
	pods := mgr.ListPods()
	if len(pods) != 2 {
		t.Fatalf("ListPods len = %d, want 2", len(pods))
	}
	// Deterministic namespace/name ordering.
	if pods[0].Name != name(0) || pods[1].Name != name(1) {
		t.Fatalf("ListPods not ordered: %s, %s", pods[0].Name, pods[1].Name)
	}
}

func TestCustomTTLAndScaleResolverMiss(t *testing.T) {
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock), WithDisruptedTTL(time.Second))
	spec := PodDisruptionBudgetSpec{
		Name:         "ttl-pdb",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromInt(8)),
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	for i := 0; i < 10; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	for i := 0; i < 2; i++ {
		if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(i), Namespace: testNS}); err != nil {
			t.Fatalf("eviction %d: %v", i, err)
		}
	}
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS}); !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("third eviction: want ErrBudgetExhausted, got %v", err)
	}

	clock.Advance(time.Second + time.Millisecond)
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS}); err != nil {
		t.Fatalf("eviction after custom TTL should pass: %v", err)
	}
}

func TestScaleResolverMissFallsBackToPodCount(t *testing.T) {
	resolver := NewMapScaleResolver()
	mgr := NewManager(WithScaleResolver(resolver))
	spec := PodDisruptionBudgetSpec{
		Name:         "orphan-pdb",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromString("50%")),
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	// Pods with a controller UID unknown to the resolver: scale lookup misses
	// and expectedPods must fall back to the observed pod count.
	for i := 0; i < 4; i++ {
		pod := readyPod(uid(i), name(i), true)
		pod.OwnerReferences = []OwnerReference{{UID: "unknown-controller", Controller: true}}
		mgr.UpsertPod(pod)
	}
	status, err := mgr.Status(testNS, "orphan-pdb")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if status.ExpectedPods != 4 {
		t.Fatalf("ExpectedPods = %d, want fallback 4", status.ExpectedPods)
	}
	if status.DesiredHealthy != 2 {
		t.Fatalf("DesiredHealthy = %d, want 2 from ceil of half of 4", status.DesiredHealthy)
	}
}

func TestNilEvictionRequestAndRealClock(t *testing.T) {
	mgr := NewManager()
	if _, err := mgr.Adjudicate(nil); err == nil {
		t.Fatal("nil request must return an error")
	}
	defaultMgr := NewManager()
	spec := PodDisruptionBudgetSpec{
		Name:         "default-clock",
		Namespace:    testNS,
		MinAvailable: minAvail(FromInt(1)),
	}
	if err := defaultMgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	if _, err := defaultMgr.Status(testNS, "default-clock"); err != nil {
		t.Fatalf("Status with default clock: %v", err)
	}
}

func TestDefaultPolicyApplied(t *testing.T) {
	// PDB without explicit unhealthy policy must behave as IfHealthyBudget.
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock))
	spec := PodDisruptionBudgetSpec{
		Name:         "default-policy",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromInt(2)),
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	mgr.UpsertPod(readyPod(uid(0), name(0), true))
	mgr.UpsertPod(readyPod(uid(1), name(1), false))

	// Two pods, minAvailable 2 -> no slot; the unready pod is not exempt.
	_, err := mgr.Adjudicate(&EvictionRequest{PodName: name(1), Namespace: testNS})
	if !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("default policy must be IfHealthyBudget, got %v", err)
	}
}
