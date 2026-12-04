package pdb

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
)

// TestFiftyConcurrentEvictions is the headline storm test: 50 distinct pods,
// a budget permitting only three disruptions and 50 goroutines racing at once.
func TestFiftyConcurrentEvictions(t *testing.T) {
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock))
	spec := PodDisruptionBudgetSpec{
		Name:         "storm-pdb",
		Namespace:    testNS,
		Selector:     LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable: minAvail(FromInt(47)),
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}

	const n = 50
	for i := 0; i < n; i++ {
		pod := readyPod(uid(i), name(i), true)
		// Keep UIDs unique even beyond single-digit helper naming.
		pod.UID = "storm-uid-" + name(i)
		mgr.UpsertPod(pod)
	}

	var allowed int64
	var rejected int64
	var wg sync.WaitGroup
	start := make(chan struct{})
	for i := 0; i < n; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			<-start
			_, err := mgr.Adjudicate(&EvictionRequest{PodName: name(idx), Namespace: testNS})
			if err == nil {
				atomic.AddInt64(&allowed, 1)
				return
			}
			if errors.Is(err, ErrBudgetExhausted) {
				atomic.AddInt64(&rejected, 1)
				return
			}
			t.Errorf("unexpected error for pod %d: %v", idx, err)
		}(i)
	}
	close(start)
	wg.Wait()

	if got := atomic.LoadInt64(&allowed); got != 3 {
		t.Fatalf("allowed = %d, want exactly 3 (50 pods, minAvailable 47)", got)
	}
	if got := atomic.LoadInt64(&rejected); got != 47 {
		t.Fatalf("rejected = %d, want 47", got)
	}

	status, err := mgr.Status(testNS, "storm-pdb")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if len(status.DisruptedPods) != 3 {
		t.Fatalf("tracked disruptions = %d, want 3", len(status.DisruptedPods))
	}
}

func TestSelectorExpressions(t *testing.T) {
	selector := LabelSelector{
		MatchLabels: map[string]string{"tier": "frontend"},
		MatchExpressions: []LabelSelectorRequirement{
			{Key: "env", Operator: SelectorOpIn, Values: []string{"prod", "staging"}},
			{Key: "debug", Operator: SelectorOpDoesNotExist},
		},
	}
	cases := []struct {
		name   string
		labels map[string]string
		want   bool
	}{
		{"matching", map[string]string{"tier": "frontend", "env": "prod"}, true},
		{"wrong tier", map[string]string{"tier": "backend", "env": "prod"}, false},
		{"env not in set", map[string]string{"tier": "frontend", "env": "dev"}, false},
		{"debug label present", map[string]string{"tier": "frontend", "env": "prod", "debug": "true"}, false},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := selector.Matches(tc.labels)
			if err != nil {
				t.Fatalf("Matches: %v", err)
			}
			if got != tc.want {
				t.Fatalf("Matches = %v, want %v", got, tc.want)
			}
		})
	}

	notIn := LabelSelector{MatchExpressions: []LabelSelectorRequirement{
		{Key: "env", Operator: SelectorOpNotIn, Values: []string{"prod"}},
	}}
	ok, _ := notIn.Matches(map[string]string{"env": "dev"})
	if !ok {
		t.Fatal("NotIn should match when value is absent from set")
	}
	exists := LabelSelector{MatchExpressions: []LabelSelectorRequirement{
		{Key: "env", Operator: SelectorOpExists},
	}}
	ok, _ = exists.Matches(map[string]string{"env": ""})
	if !ok {
		t.Fatal("Exists should match even for empty value")
	}
}

func TestDeletingPodReleasesThroughIdempotentPath(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	for i := 0; i < 10; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS}); err != nil {
		t.Fatalf("first eviction: %v", err)
	}

	// API marks the pod deleting; status sync must reclaim the record and the
	// pod must accept repeated eviction calls idempotently.
	pod := readyPod(uid(0), name(0), true)
	pod.DeletionTimestamp = clock.Now()
	mgr.UpsertPod(pod)

	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS})
	if err != nil || !decision.Idempotent {
		t.Fatalf("deleting pod eviction: %+v %v", decision, err)
	}
	status, _ := mgr.Status(testNS, "web-pdb")
	if _, present := status.DisruptedPods[uid(0)]; present {
		t.Fatal("deleting pod disruption record must be pruned")
	}
	// Current healthy excludes deleting pods, so with 9 healthy remaining and
	// desired 8 there is again one usable slot.
	if status.DisruptionsAllowed != 1 {
		t.Fatalf("DisruptionsAllowed = %d, want 1", status.DisruptionsAllowed)
	}

	// Hard delete also clears bookkeeping on every PDB.
	mgr.DeletePod(testNS, name(1))
	if _, err := mgr.Adjudicate(&EvictionRequest{PodName: name(1), Namespace: testNS}); !errors.Is(err, ErrPodNotFound) {
		t.Fatalf("want ErrPodNotFound after DeletePod, got %v", err)
	}
}
