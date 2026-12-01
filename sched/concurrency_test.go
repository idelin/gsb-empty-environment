package sched

import (
	"context"
	"testing"
	"time"
)

func newConcurrencyEnv(t *testing.T, policy ConcurrencyPolicy, gate <-chan struct{}) (*Scheduler, *scriptedHandler, *VirtualClock, JobStore, LeaseStore) {
	t.Helper()
	ctx := context.Background()
	clock := NewVirtualClock(time.Date(2026, 6, 15, 10, 0, 0, 0, time.UTC))
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(gate)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "concurrency")
	mustAddJob(t, ctx, scheduler, &Job{
		ID: "conc-job", CronExpr: "* * * * *", Timezone: "UTC",
		Concurrency: policy, Misfire: MisfireSkipAll, Enabled: true,
	})
	return scheduler, handler, clock, jobs, leases
}

func TestConcurrencyForbidSuppressesOverlap(t *testing.T) {
	ctx := context.Background()
	gate := make(chan struct{})
	scheduler, handler, clock, _, leases := newConcurrencyEnv(t, ConcurrencyForbid, gate)

	// Slot 10:01 starts and blocks inside the handler.
	clock.Advance(time.Minute)
	report1, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if len(report1.Jobs[0].Dispatched) != 1 {
		t.Fatalf("first tick dispatched = %v; want [10:01]", report1.Jobs[0].Dispatched)
	}
	waitSignal(t, handler.started, time.Second)
	if got := scheduler.active.activeCount("conc-job"); got != 1 {
		t.Fatalf("active runs = %d; want 1", got)
	}

	// Slot 10:02 arrives while the first run is still active: Forbid suppresses.
	clock.Advance(time.Minute)
	report2, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	jr2 := report2.Jobs[0]
	if len(jr2.Dispatched) != 0 {
		t.Fatalf("Forbid must not dispatch overlapping slot, got %v", jr2.Dispatched)
	}
	if len(jr2.Skipped) != 1 || jr2.Skipped[0].Reason != "concurrency_forbid" {
		t.Fatalf("expected one concurrency_forbid skip, got %+v", jr2.Skipped)
	}
	if calls := handler.snapshot(); len(calls) != 1 {
		t.Fatalf("handler calls while blocked = %d; want 1 (%+v)", len(calls), calls)
	}

	// Release the first run and wait for full completion.
	close(gate)
	waitForCalls(t, handler, 1, 5*time.Second)
	waitIdle(t, scheduler, 5*time.Second)

	// Slot 10:03 now runs normally.
	clock.Advance(time.Minute)
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitForCalls(t, handler, 2, 5*time.Second)
	assertTimeSequence(t, handler.ats(), []time.Time{
		time.Date(2026, 6, 15, 10, 1, 0, 0, time.UTC),
		time.Date(2026, 6, 15, 10, 3, 0, 0, time.UTC),
	})

	// The suppressed 10:02 slot still has a completed lease record (closed as
	// policy-suppressed) and all three keys exist exactly once.
	slotLeases, err := leases.ListSlots(ctx, "conc-job")
	if err != nil {
		t.Fatal(err)
	}
	if len(slotLeases) != 3 {
		t.Fatalf("lease rows = %d; want 3", len(slotLeases))
	}
	for _, lease := range slotLeases {
		if lease.Status != SlotCompleted {
			t.Fatalf("lease %s not completed: %+v", lease.Key, lease)
		}
	}
}

func TestConcurrencyAllowRunsOverlapping(t *testing.T) {
	ctx := context.Background()
	gate := make(chan struct{})
	scheduler, handler, clock, _, _ := newConcurrencyEnv(t, ConcurrencyAllow, gate)

	clock.Advance(time.Minute) // 10:01
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitSignal(t, handler.started, time.Second)

	clock.Advance(time.Minute) // 10:02
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if len(report.Jobs[0].Dispatched) != 1 {
		t.Fatalf("Allow second tick dispatched = %v; want one", report.Jobs[0].Dispatched)
	}
	waitSignal(t, handler.started, time.Second)
	if got := scheduler.active.activeCount("conc-job"); got != 2 {
		t.Fatalf("active runs = %d; want 2 overlapping", got)
	}

	close(gate)
	waitForCalls(t, handler, 2, 5*time.Second)
	waitIdle(t, scheduler, 5*time.Second)
	assertTimeSequence(t, handler.ats(), []time.Time{
		time.Date(2026, 6, 15, 10, 1, 0, 0, time.UTC),
		time.Date(2026, 6, 15, 10, 2, 0, 0, time.UTC),
	})
}

func TestConcurrencyReplaceCancelsPreviousRun(t *testing.T) {
	ctx := context.Background()
	gate := make(chan struct{})
	scheduler, handler, clock, _, _ := newConcurrencyEnv(t, ConcurrencyReplace, gate)

	clock.Advance(time.Minute) // 10:01 first run blocks
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitSignal(t, handler.started, time.Second)

	clock.Advance(time.Minute) // 10:02 replaces the first run
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if len(report.Jobs[0].Dispatched) != 1 {
		t.Fatalf("Replace tick dispatched = %v; want one new run", report.Jobs[0].Dispatched)
	}
	waitSignal(t, handler.started, time.Second)

	// The replaced run must observe context cancellation.
	deadline := time.Now().Add(2 * time.Second)
	for time.Now().Before(deadline) {
		calls := handler.snapshot()
		if len(calls) >= 1 && calls[0].ctxErr == context.Canceled {
			break
		}
		time.Sleep(2 * time.Millisecond)
	}
	calls := handler.snapshot()
	if len(calls) != 2 {
		t.Fatalf("calls = %d; want 2 (replaced + replacement)", len(calls))
	}
	if calls[0].ctxErr != context.Canceled {
		t.Fatalf("replaced run ctxErr = %v; want context.Canceled", calls[0].ctxErr)
	}
	if calls[1].ctxErr != nil {
		t.Fatalf("replacement run ctxErr = %v; want nil while blocked", calls[1].ctxErr)
	}

	close(gate)
	waitForCalls(t, handler, 2, 5*time.Second)
	waitIdle(t, scheduler, 5*time.Second)
	calls = handler.snapshot()
	if calls[1].ctxErr != nil {
		t.Fatalf("replacement run finished with ctxErr=%v; want nil", calls[1].ctxErr)
	}
	assertTimeSequence(t, handler.ats(), []time.Time{
		time.Date(2026, 6, 15, 10, 1, 0, 0, time.UTC),
		time.Date(2026, 6, 15, 10, 2, 0, 0, time.UTC),
	})
}
