package chaos_test

import (
	"context"
	"errors"
	"fmt"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-4186be676a/chaos"
)

func TestCoordinatorOverlapTargetAndFaultDomain(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	planA := testPlan("overlap-a", idsSelector("t1", "t2"), 250*time.Millisecond)
	planD := testPlan("domain-d", idsSelector("t9"), 250*time.Millisecond)

	var wg sync.WaitGroup
	wg.Add(2)
	var resultA, resultD *chaos.RunResult
	var errA, errD error
	go func() {
		defer wg.Done()
		resultA, errA = engine.Run(ctx, planA)
	}()
	go func() {
		defer wg.Done()
		resultD, errD = engine.Run(ctx, planD)
	}()

	waitUntil(t, time.Second, func() bool {
		return engine.Coordinator().ActiveCount() == 2
	}, "two active coordination leases")

	// Target-set intersection with run A (t2).
	overlapTarget := testPlan("overlap-b", idsSelector("t2", "t3"), 20*time.Millisecond)
	resultB, errB := engine.Run(ctx, overlapTarget)
	if !errors.Is(errB, chaos.ErrOverlap) {
		t.Fatalf("target overlap: want ErrOverlap, got %v", errB)
	}
	var overlapErr *chaos.OverlapError
	if !errors.As(errB, &overlapErr) {
		t.Fatalf("target overlap: want *OverlapError, got %T", errB)
	}
	if !containsString(overlapErr.ConflictingTargets, "t2") {
		t.Fatalf("conflicting targets %v do not include t2", overlapErr.ConflictingTargets)
	}
	if resultB == nil || resultB.Status != chaos.StatusRejected {
		t.Fatalf("overlap result status = %v, want rejected", resultB)
	}
	if !ledgerHasType(resultB.Ledger, chaos.EvtMutexConflict) {
		t.Fatal("overlap ledger missing mutex_conflict event")
	}
	if err := resultB.Ledger.Verify(); err != nil {
		t.Fatalf("overlap ledger verify: %v", err)
	}

	// Shared fault domain with run D: t9 and t10 are both in rack-7.
	overlapDomain := testPlan("overlap-e", idsSelector("t10"), 20*time.Millisecond)
	_, errE := engine.Run(ctx, overlapDomain)
	if !errors.Is(errE, chaos.ErrOverlap) {
		t.Fatalf("domain overlap: want ErrOverlap, got %v", errE)
	}
	if !errors.As(errE, &overlapErr) {
		t.Fatalf("domain overlap: want *OverlapError, got %T", errE)
	}
	if !containsString(overlapErr.ConflictingDomains, "rack-7") {
		t.Fatalf("conflicting domains %v do not include rack-7", overlapErr.ConflictingDomains)
	}

	wg.Wait()
	if errA != nil {
		t.Fatalf("run A unexpected error: %v", errA)
	}
	if resultA.Status != chaos.StatusCompleted {
		t.Fatalf("run A status = %s", resultA.Status)
	}
	if errD != nil {
		t.Fatalf("run D unexpected error: %v", errD)
	}
	if resultD.Status != chaos.StatusCompleted {
		t.Fatalf("run D status = %s", resultD.Status)
	}
	if engine.Coordinator().ActiveCount() != 0 {
		t.Fatal("coordinator did not release all leases")
	}
	if err := resultA.Ledger.Verify(); err != nil {
		t.Fatalf("run A ledger verify: %v", err)
	}
	if err := resultD.Ledger.Verify(); err != nil {
		t.Fatalf("run D ledger verify: %v", err)
	}
}

func TestCoordinatorConcurrentSameSetSingleWinner(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	const contenders = 16
	outcomes := make(chan runOutcome, contenders)
	start := make(chan struct{})
	plan := testPlan("hammer-same-set", idsSelector("t1", "t2"), 5*time.Second)

	for i := 0; i < contenders; i++ {
		go func() {
			<-start
			result, err := engine.Run(ctx, plan)
			outcomes <- runOutcome{result: result, err: err}
		}()
	}
	close(start)

	waitUntil(t, 2*time.Second, func() bool {
		return engine.Coordinator().ActiveCount() == 1
	}, "exactly one winner lease")

	// The other contenders must all be rejected by the global fence.
	conflicts := 0
	for i := 0; i < contenders-1; i++ {
		select {
		case outcome := <-outcomes:
			if !errors.Is(outcome.err, chaos.ErrOverlap) {
				t.Fatalf("contender %d: want ErrOverlap, got err=%v", i, outcome.err)
			}
			if outcome.result == nil || outcome.result.Status != chaos.StatusRejected {
				t.Fatalf("contender %d: result status unexpected: %+v", i, outcome.result)
			}
			conflicts++
		case <-time.After(3 * time.Second):
			t.Fatalf("timed out collecting conflict outcomes (got %d/%d)", conflicts, contenders-1)
		}
	}
	if conflicts != contenders-1 {
		t.Fatalf("conflict count = %d, want %d", conflicts, contenders-1)
	}

	// Release the long-running winner through the emergency stop.
	engine.Kill()
	select {
	case winner := <-outcomes:
		if winner.err != nil {
			t.Fatalf("winner run returned error: %v", winner.err)
		}
		if winner.result.Status != chaos.StatusAborted ||
			winner.result.AbortReason != chaos.AbortKillSwitch {
			t.Fatalf("winner status=%s reason=%s, want aborted/kill_switch",
				winner.result.Status, winner.result.AbortReason)
		}
		if len(winner.result.Rollbacks) != 2 {
			t.Fatalf("winner rollback records = %d, want 2", len(winner.result.Rollbacks))
		}
		if hook.ActiveCount() != 0 {
			t.Fatal("winner injections still active after kill recovery")
		}
	case <-time.After(3 * time.Second):
		t.Fatal("winner did not finish after Kill")
	}

	if engine.Coordinator().ActiveCount() != 0 {
		t.Fatal("winner lease leaked")
	}
}

func TestEngineConcurrentDisjointExperimentsRace(t *testing.T) {
	catalog := sampleCatalog()
	hook := NewScriptedHook()
	// A shared coordinator is the platform-wide fence; one engine is enough
	// here, and the shared hook exercises concurrent safe callbacks.
	engine := newTestEngine(t, catalog, hook)
	ctx := context.Background()

	disjointSets := [][]string{
		{"t1"}, {"t2"}, {"t3"}, {"t4"},
		{"t5"}, {"t6"}, {"t7"}, {"t8"},
	}

	var wg sync.WaitGroup
	errCh := make(chan error, len(disjointSets))
	for index, ids := range disjointSets {
		wg.Add(1)
		go func(index int, ids []string) {
			defer wg.Done()
			plan := testPlan(fmt.Sprintf("disjoint-%d", index), idsSelector(ids...), 60*time.Millisecond, latencyAction())
			plan.Probes = []chaos.Probe{{
				Name:             "steady",
				Interval:         8 * time.Millisecond,
				FailureThreshold: 3,
				Check:            func(context.Context) error { return nil },
			}}
			result, err := engine.Run(ctx, plan)
			if err != nil {
				errCh <- fmt.Errorf("run %d: %w", index, err)
				return
			}
			if result.Status != chaos.StatusCompleted {
				errCh <- fmt.Errorf("run %d status=%s reason=%s", index, result.Status, result.AbortReason)
				return
			}
			if err := result.Ledger.Verify(); err != nil {
				errCh <- fmt.Errorf("run %d ledger: %w", index, err)
				return
			}
			errCh <- nil
		}(index, ids)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatal(err)
		}
	}

	if got := len(hook.InjectOrder()); got != len(disjointSets) {
		t.Fatalf("inject calls = %d, want %d", got, len(disjointSets))
	}
	if got := len(hook.RollbackOrder()); got != len(disjointSets) {
		t.Fatalf("rollback calls = %d, want %d", got, len(disjointSets))
	}
	if hook.ActiveCount() != 0 {
		t.Fatal("shared hook reports active injections after all runs")
	}
	if engine.Coordinator().ActiveCount() != 0 {
		t.Fatal("coordinator active count non-zero after concurrent runs")
	}
}

func TestCoordinatorSharedViaOptionAcrossEngines(t *testing.T) {
	catalog := sampleCatalog()
	coordinator := chaos.NewCoordinator()
	engine1 := newTestEngine(t, catalog, NewScriptedHook(), chaos.WithCoordinator(coordinator))
	engine2 := newTestEngine(t, catalog, NewScriptedHook(), chaos.WithCoordinator(coordinator))
	ctx := context.Background()

	plan1 := testPlan("shared-coord-1", idsSelector("t1"), 200*time.Millisecond)
	var wg sync.WaitGroup
	wg.Add(1)
	go func() {
		defer wg.Done()
		_, _ = engine1.Run(ctx, plan1)
	}()
	waitUntil(t, time.Second, func() bool { return coordinator.ActiveCount() == 1 }, "shared lease")

	_, err := engine2.Run(ctx, testPlan("shared-coord-2", idsSelector("t1"), 10*time.Millisecond))
	if !errors.Is(err, chaos.ErrOverlap) {
		t.Fatalf("shared coordinator must fence across engines, got %v", err)
	}
	wg.Wait()
}
