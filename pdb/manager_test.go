package pdb

import (
	"errors"
	"sync"
	"testing"
	"time"
)

type fakeClock struct {
	mu  sync.Mutex
	now time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{now: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
}

func (c *fakeClock) Now() time.Time {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.now
}

func (c *fakeClock) Advance(d time.Duration) {
	c.mu.Lock()
	defer c.mu.Unlock()
	c.now = c.now.Add(d)
}

const testNS = "ns1"

func readyPod(uid, name string, ready bool) *Pod {
	return &Pod{
		UID:             uid,
		Name:            name,
		Namespace:       testNS,
		NodeName:        "node-" + name,
		Phase:           PodRunning,
		Ready:           ready,
		Labels:          map[string]string{"app": "web"},
		ResourceVersion: "v1",
	}
}

func newTestManager(t *testing.T, clock Clock) *Manager {
	t.Helper()
	mgr := NewManager(WithClock(clock))
	spec := PodDisruptionBudgetSpec{
		Name:            "web-pdb",
		Namespace:       testNS,
		Selector:        LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable:    minAvail(FromInt(8)),
		UnhealthyPolicy: IfHealthyBudget,
		ResourceVersion: "rv-1",
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	return mgr
}

func TestStatusComputation(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	for i := 0; i < 10; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), i < 9))
	}

	status, err := mgr.Status(testNS, "web-pdb")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if status.ExpectedPods != 10 {
		t.Fatalf("ExpectedPods = %d, want 10", status.ExpectedPods)
	}
	if status.CurrentHealthy != 9 {
		t.Fatalf("CurrentHealthy = %d, want 9", status.CurrentHealthy)
	}
	if status.DesiredHealthy != 8 {
		t.Fatalf("DesiredHealthy = %d, want 8", status.DesiredHealthy)
	}
	if status.DisruptionsAllowed != 1 {
		t.Fatalf("DisruptionsAllowed = %d, want 1", status.DisruptionsAllowed)
	}
}

func TestExpectedPodsFromControllerScale(t *testing.T) {
	clock := newFakeClock()
	resolver := NewMapScaleResolver()
	resolver.Set("deploy-uid", ControllerScale{Replicas: 12})
	mgr := NewManager(WithClock(clock), WithScaleResolver(resolver))

	spec := PodDisruptionBudgetSpec{
		Name:         "web-pdb",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromString("50%")),
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	// Only 10 pods exist although the controller now desires 12.
	for i := 0; i < 10; i++ {
		pod := readyPod(uid(i), name(i), true)
		pod.OwnerReferences = []OwnerReference{{UID: "deploy-uid", Kind: "ReplicaSet", Controller: true}}
		mgr.UpsertPod(pod)
	}

	status, err := mgr.Status(testNS, "web-pdb")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if status.ExpectedPods != 12 {
		t.Fatalf("ExpectedPods = %d, want 12 (controller scale)", status.ExpectedPods)
	}
	// ceil(50% * 12) = 6
	if status.DesiredHealthy != 6 {
		t.Fatalf("DesiredHealthy = %d, want 6", status.DesiredHealthy)
	}
}

func TestAdjudicateBasicBudget(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	for i := 0; i < 10; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}

	// minAvailable 8 of 10 -> exactly two slots.
	for i := 0; i < 2; i++ {
		decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(i), Namespace: testNS})
		if err != nil || !decision.Allowed {
			t.Fatalf("eviction %d should pass: decision=%+v err=%v", i, decision, err)
		}
	}

	_, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS})
	if !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("third eviction: want ErrBudgetExhausted, got %v", err)
	}

	// Same in-flight pod retried idempotently, no third deduction.
	retry, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS})
	if err != nil {
		t.Fatalf("idempotent retry: %v", err)
	}
	if !retry.Idempotent {
		t.Fatalf("retry decision should be idempotent: %+v", retry)
	}

	// Releasing one slot via deletion frees capacity again.
	mgr.MarkPodDeleted(uid(0))
	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS})
	if err != nil || !decision.Allowed {
		t.Fatalf("eviction after slot release should pass: %+v %v", decision, err)
	}
}

func TestResourceVersionConflict(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	mgr.UpsertPod(readyPod(uid(0), name(0), true))

	_, err := mgr.Adjudicate(&EvictionRequest{
		PodName:            name(0),
		Namespace:          testNS,
		PodResourceVersion: "stale-version",
	})
	if !errors.Is(err, ErrConflict) {
		t.Fatalf("want ErrConflict, got %v", err)
	}
}

func TestUnscheduledAndMissingPod(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	pending := readyPod(uid(0), name(0), true)
	pending.NodeName = ""
	mgr.UpsertPod(pending)

	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS}); !errors.Is(err, ErrPodNotScheduled) {
		t.Fatalf("want ErrPodNotScheduled, got %v", err)
	}
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: "ghost", Namespace: testNS}); !errors.Is(err, ErrPodNotFound) {
		t.Fatalf("want ErrPodNotFound, got %v", err)
	}
}

func TestUnhealthyPolicyIfHealthyBudget(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	// 9 ready + 1 running-not-ready; minAvailable 8 -> one slot.
	for i := 0; i < 9; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	mgr.UpsertPod(readyPod(uid(9), name(9), false))

	// Unhealthy pod still consumes the single slot under IfHealthyBudget.
	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(9), Namespace: testNS})
	if err != nil || !decision.Allowed || decision.Exempt {
		t.Fatalf("unhealthy eviction under IfHealthyBudget must consume budget: %+v %v", decision, err)
	}

	// Neither ready nor further unhealthy pods can now be evicted.
	_, err = mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS})
	if !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("ready eviction after exhausted slot: want ErrBudgetExhausted, got %v", err)
	}
	_, err = mgr.Adjudicate(&EvictionRequest{PodName: name(9), Namespace: testNS})
	if err != nil {
		t.Fatalf("retry of tracked unhealthy pod must be idempotent, got %v", err)
	}
}

func TestUnhealthyPolicyAlwaysAllow(t *testing.T) {
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock))
	spec := PodDisruptionBudgetSpec{
		Name:            "web-pdb",
		Namespace:       testNS,
		Selector:        LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable:    minAvail(FromInt(8)),
		UnhealthyPolicy: AlwaysAllow,
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}
	// 9 ready + 1 running-not-ready -> one slot, consumed by the first ready pod.
	for i := 0; i < 9; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	mgr.UpsertPod(readyPod(uid(9), name(9), false))

	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS}); err != nil {
		t.Fatalf("ready eviction: %v", err)
	}
	_, err := mgr.Adjudicate(&EvictionRequest{PodName: name(1), Namespace: testNS})
	if !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("second ready eviction: want ErrBudgetExhausted, got %v", err)
	}

	// The Running-but-not-Ready pod is exempt even with zero slots remaining.
	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(9), Namespace: testNS})
	if err != nil || !decision.Allowed || !decision.Exempt {
		t.Fatalf("AlwaysAllow unhealthy eviction must be exempt: %+v %v", decision, err)
	}

	// A Pending (not Running) unready pod does not qualify for the exemption.
	pending := readyPod(uid(10), name(10), false)
	pending.Phase = PodPending
	mgr.UpsertPod(pending)
	_, err = mgr.Adjudicate(&EvictionRequest{PodName: name(10), Namespace: testNS})
	if !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("pending unready eviction: want ErrBudgetExhausted, got %v", err)
	}
}

func TestMultiplePDBOverlapRejected(t *testing.T) {
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock))
	first := PodDisruptionBudgetSpec{
		Name:         "pdb-a",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromInt(1)),
	}
	second := PodDisruptionBudgetSpec{
		Name:         "pdb-b",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromInt(1)),
	}
	if err := mgr.UpsertPDB(first); err != nil {
		t.Fatalf("UpsertPDB first: %v", err)
	}
	if err := mgr.UpsertPDB(second); err != nil {
		t.Fatalf("UpsertPDB second: %v", err)
	}
	mgr.UpsertPod(readyPod(uid(0), name(0), true))

	_, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS})
	if !errors.Is(err, ErrMultiplePDBs) {
		t.Fatalf("want ErrMultiplePDBs, got %v", err)
	}
}

func TestDisruptedPodExpiry(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	for i := 0; i < 10; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	for i := 0; i < 2; i++ {
		if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(i), Namespace: testNS}); err != nil {
			t.Fatalf("eviction %d: %v", i, err)
		}
	}
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS}); !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("third eviction before expiry: want ErrBudgetExhausted, got %v", err)
	}

	// Just inside the 2-minute window the record is still held.
	clock.Advance(2*time.Minute - time.Second)
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS}); !errors.Is(err, ErrBudgetExhausted) {
		t.Fatalf("eviction inside TTL: want ErrBudgetExhausted, got %v", err)
	}

	// Past the safety timeout the stale record is reclaimed and capacity returns.
	clock.Advance(2 * time.Second)
	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(2), Namespace: testNS})
	if err != nil || !decision.Allowed {
		t.Fatalf("eviction after TTL expiry should pass: %+v %v", decision, err)
	}
}

func uid(i int) string { return "pod-uid-" + name(i) }
func name(i int) string {
	return "pod-" + string(rune('0'+i))
}
