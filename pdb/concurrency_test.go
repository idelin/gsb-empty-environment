package pdb

import (
	"errors"
	"sync"
	"sync/atomic"
	"testing"
)

func TestConcurrentEvictionsRespectBudget(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)

	const totalPods = 10
	const requestsPerPod = 5
	const totalRequests = totalPods * requestsPerPod
	for i := 0; i < totalPods; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}

	var wg sync.WaitGroup
	var allowed int64
	var rejected int64
	var overlapOrConflict int64
	start := make(chan struct{})

	for i := 0; i < totalPods; i++ {
		for j := 0; j < requestsPerPod; j++ {
			wg.Add(1)
			go func(podIndex int) {
				defer wg.Done()
				<-start
				decision, err := mgr.Adjudicate(&EvictionRequest{
					PodName:   name(podIndex),
					Namespace: testNS,
					// Every request pins the same optimistic version; stale
					// callers must surface as conflicts, never as extra slots.
					PodResourceVersion: "v1",
				})
				switch {
				case err == nil && decision.Allowed:
					if decision.Idempotent {
						return
					}
					atomic.AddInt64(&allowed, 1)
				case errors.Is(err, ErrBudgetExhausted):
					atomic.AddInt64(&rejected, 1)
				case errors.Is(err, ErrConflict):
					atomic.AddInt64(&overlapOrConflict, 1)
				default:
					t.Errorf("unexpected adjudication error: %v", err)
				}
			}(i)
		}
	}

	close(start)
	wg.Wait()

	// minAvailable=8 over 10 ready pods leaves exactly two budget slots.
	if got := atomic.LoadInt64(&allowed); got != 2 {
		t.Fatalf("allowed evictions = %d, want exactly 2 (budget floor)", got)
	}
	// 8 idempotent retries per admitted pod are not rejections either.
	if atomic.LoadInt64(&rejected)+atomic.LoadInt64(&overlapOrConflict) != totalRequests-2-8 {
		t.Fatalf("unexpected decision counts: allowed=%d rejected=%d conflicts=%d",
			allowed, rejected, overlapOrConflict)
	}

	status, err := mgr.Status(testNS, "web-pdb")
	if err != nil {
		t.Fatalf("Status: %v", err)
	}
	if len(status.DisruptedPods) != 2 {
		t.Fatalf("DisruptedPods = %d entries, want 2: %v",
			len(status.DisruptedPods), status.DisruptedPods)
	}
}

func TestConcurrentAlwaysAllowUnhealthyStorm(t *testing.T) {
	clock := newFakeClock()
	mgr := NewManager(WithClock(clock))
	spec := PodDisruptionBudgetSpec{
		Name:            "drain-pdb",
		Namespace:       testNS,
		Selector:        LabelSelector{MatchLabels: map[string]string{"app": "web"}},
		MinAvailable:    minAvail(FromInt(8)),
		UnhealthyPolicy: AlwaysAllow,
	}
	if err := mgr.UpsertPDB(spec); err != nil {
		t.Fatalf("UpsertPDB: %v", err)
	}

	const totalReadyForDrain = 8
	for i := 0; i < totalReadyForDrain; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), true))
	}
	// Two unhealthy pods that must remain drainable even at zero slots.
	for i := totalReadyForDrain; i < totalReadyForDrain+2; i++ {
		mgr.UpsertPod(readyPod(uid(i), name(i), false))
	}

	var wg sync.WaitGroup
	var allowed int64
	var exempt int64
	start := make(chan struct{})
	for i := 0; i < totalReadyForDrain+2; i++ {
		wg.Add(1)
		go func(idx int) {
			defer wg.Done()
			<-start
			decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(idx), Namespace: testNS})
			if err != nil {
				if errors.Is(err, ErrBudgetExhausted) && idx < totalReadyForDrain {
					return
				}
				t.Errorf("eviction %d: unexpected error %v", idx, err)
				return
			}
			if decision.Exempt {
				atomic.AddInt64(&exempt, 1)
			} else {
				atomic.AddInt64(&allowed, 1)
			}
		}(i)
	}
	close(start)
	wg.Wait()

	// minAvailable equals the ready count: zero budget slots, so no ready pod
	// can be admitted; both unready pods pass via the AlwaysAllow exemption.
	if got := atomic.LoadInt64(&allowed); got != 0 {
		t.Fatalf("budget evictions = %d, want 0", got)
	}
	if got := atomic.LoadInt64(&exempt); got != 2 {
		t.Fatalf("exempt evictions = %d, want 2", got)
	}
}

func TestNoPDBMatchesAllowsEviction(t *testing.T) {
	clock := newFakeClock()
	mgr := newTestManager(t, clock)
	pod := readyPod(uid(0), name(0), true)
	pod.Labels = map[string]string{"app": "other"}
	mgr.UpsertPod(pod)

	decision, err := mgr.Adjudicate(&EvictionRequest{PodName: name(0), Namespace: testNS})
	if err != nil || !decision.Allowed || decision.PDBName != "" {
		t.Fatalf("unprotected pod eviction: decision=%+v err=%v", decision, err)
	}
}
