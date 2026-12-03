package alua_test

import (
	"context"
	"errors"
	"testing"
	"time"

	"prescreen.local/ps-706b897d05/alua"
)

// TestProbePathAndLoopDamping exercises the Backend.Probe intake path and the
// background prober loop end to end: two failed probes damp the path down,
// then two successful probes recover it.
func TestProbePathAndLoopDamping(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.ProbeError = func(_ string, call int) error {
		if call <= 2 {
			return errors.New("test unit ready timeout")
		}
		return nil
	}
	m := newTestManager(t, alua.Config{
		Damp: alua.DampConfig{FailThreshold: 2, RecoverThreshold: 2},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized})

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go m.RunProbeLoop(ctx, 20*time.Millisecond)

	waitFor(t, 2*time.Second, func() bool {
		p, ok := m.GetPath("a")
		return ok && !p.LinkUp
	}, "two failed probes damp path down")
	waitFor(t, 2*time.Second, func() bool {
		p, ok := m.GetPath("a")
		return ok && p.LinkUp
	}, "two successful probes recover path")

	if s := m.Stats(); s.PathDowns < 1 || s.PathRecoveries < 1 {
		t.Fatalf("damping counters = %+v", s)
	}
}

// TestFatalErrorTerminatesImmediately ensures non-classified errors do not
// trigger retries/STPG storms.
func TestFatalErrorTerminatesImmediately(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.DispatchError = func(string, int, *alua.Request) error {
		return errors.New("illegal request: invalid LBA")
	}
	m := newTestManager(t, alua.Config{MaxAttempts: 5}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized})

	_, err := m.Submit(context.Background(), writeRequest(1, 0, "x"))
	if err == nil || err.Error() != "illegal request: invalid LBA" {
		t.Fatalf("expected raw fatal error, got %v", err)
	}
	if s := m.Stats(); s.Dispatched != 1 || s.FailoverCycles != 0 {
		t.Fatalf("fatal error must dispatch once without failover: %+v", s)
	}
}

// TestRetryExhaustionAndCoalescedSwitchBounds verifies that a persistently
// retryable failure replays through coalesced STPG cycles and terminates
// with ErrRetryExhausted after MaxAttempts.
func TestRetryExhaustionAndCoalescedSwitchBounds(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.DispatchError = func(pathID string, _ int, _ *alua.Request) error {
		return alua.NewTransportError(pathID, "write", errors.New("link permanently reset"))
	}
	m := newTestManager(t, alua.Config{
		MaxAttempts:      3,
		SwitchTimeout:    time.Second,
		STPGPollInterval: 2 * time.Millisecond,
		Damp:             alua.DampConfig{FailThreshold: 10},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})

	start := time.Now()
	_, err := m.Submit(context.Background(), writeRequest(1, 0, "x"))
	if !errors.Is(err, alua.ErrRetryExhausted) {
		t.Fatalf("err = %v, want ErrRetryExhausted", err)
	}
	if elapsed := time.Since(start); elapsed > 3*time.Second {
		t.Fatalf("exhaustion took %v", elapsed)
	}
	s := m.Stats()
	if s.Dispatched != 3 {
		t.Fatalf("Dispatched=%d want 3 attempts", s.Dispatched)
	}
	if s.Failed != 1 {
		t.Fatalf("Failed=%d want 1 terminal request", s.Failed)
	}
	if len(fake.snapshotDispatches()) != 3 {
		t.Fatal("backend dispatch count mismatch")
	}
}

// TestRemovePathUpdatesSelection checks path unregistration.
func TestRemovePathUpdatesSelection(t *testing.T) {
	m := newTestManager(t, alua.Config{}, newFakeArray())
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized})
	addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateNonOptimized})
	if err := m.RemovePath("b"); err != nil {
		t.Fatal(err)
	}
	d := m.Select()
	if d.PathID != "a" {
		t.Fatalf("after remove b selection = %+v", d)
	}
	if err := m.RemovePath("missing"); !errors.Is(err, alua.ErrNoPath) {
		t.Fatalf("remove missing = %v want ErrNoPath", err)
	}
}

// TestCallerContextCancelUnblocksQueue verifies caller cancellation terminates
// a queued request even without QueueTimeout.
func TestCallerContextCancelUnblocksQueue(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateUnavailable, true)
	m := newTestManager(t, alua.Config{
		Damp: alua.DampConfig{FailThreshold: 1, RecoverThreshold: 1},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateUnavailable})
	if err := m.ReportProbeResult("a", errors.New("down")); err != nil {
		t.Fatal(err)
	}

	ctx, cancel := context.WithCancel(context.Background())
	done := make(chan error, 1)
	go func() {
		_, err := m.Submit(ctx, writeRequest(1, 0, "x"))
		done <- err
	}()
	time.Sleep(80 * time.Millisecond)
	cancel()
	select {
	case err := <-done:
		if !errors.Is(err, context.Canceled) {
			t.Fatalf("Submit err = %v, want context.Canceled", err)
		}
	case <-time.After(2 * time.Second):
		t.Fatal("cancel did not unblock queued Submit")
	}
}
