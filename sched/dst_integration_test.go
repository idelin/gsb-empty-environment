package sched

import (
	"context"
	"testing"
	"time"

	"prescreen.local/ps-59d261043b/cron"
)

// TestSchedulerDSTFallBackNoDoubleFire drives the real Scheduler with a
// virtual clock across the America/New_York fall-back repeated 01:30.
func TestSchedulerDSTFallBackNoDoubleFire(t *testing.T) {
	ctx := context.Background()
	// 2026-11-01 05:00Z == 01:00 EDT, one hour before the ambiguous 01:30.
	clock := NewVirtualClock(time.Date(2026, 11, 1, 5, 0, 0, 0, time.UTC))
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "dst-fall")

	mustAddJob(t, ctx, scheduler, &Job{
		ID: "dst-fall-job", CronExpr: "30 1 * * *", Timezone: "America/New_York",
		Concurrency: ConcurrencyAllow, Misfire: MisfireSkipAll, Enabled: true,
	})

	// Advance to 06:31Z: the canonical (first-occurrence) 01:30 slot at
	// 05:30Z is due; the second 01:30 occurrence at 06:30Z is suppressed.
	clock.Set(time.Date(2026, 11, 1, 6, 31, 0, 0, time.UTC))
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if report.Jobs[0].SlotCount != 1 {
		t.Fatalf("SlotCount = %d; want 1 canonical slot", report.Jobs[0].SlotCount)
	}
	waitForCalls(t, handler, 1, 5*time.Second)
	wantAt := time.Date(2026, 11, 1, 5, 30, 0, 0, time.UTC)
	assertTimeSequence(t, handler.ats(), []time.Time{wantAt})

	// Tick again past the second occurrence and into 02:00 EST: no new slot
	// for the repeated wall minute and no duplicate execution.
	clock.Set(time.Date(2026, 11, 1, 7, 1, 0, 0, time.UTC))
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	assertCallCount(t, handler, 1)

	// The lease key for the slot is unique and completed exactly once.
	lease, err := leases.GetSlot(ctx, SlotKey{JobID: "dst-fall-job", ScheduledAt: wantAt})
	if err != nil || lease == nil || lease.Status != SlotCompleted {
		t.Fatalf("slot lease = %+v err=%v; want completed", lease, err)
	}
}

// TestSchedulerDSTSpringGapShift verifies a nonexistent 02:30 spring slot is
// shifted to 07:30Z (03:30 EDT) and executed under the default GapShift.
func TestSchedulerDSTSpringGapShift(t *testing.T) {
	ctx := context.Background()
	clock := NewVirtualClock(time.Date(2026, 3, 8, 6, 0, 0, 0, time.UTC)) // 01:00 EST
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "dst-gap")

	mustAddJob(t, ctx, scheduler, &Job{
		ID: "dst-gap-job", CronExpr: "30 2 * * *", Timezone: "America/New_York",
		Concurrency: ConcurrencyAllow, Misfire: MisfireSkipAll, Enabled: true,
	})

	clock.Set(time.Date(2026, 3, 8, 8, 0, 0, 0, time.UTC)) // 04:00 EDT, after jump
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if report.Jobs[0].SlotCount != 1 {
		t.Fatalf("SlotCount = %d; want 1 shifted slot", report.Jobs[0].SlotCount)
	}
	waitForCalls(t, handler, 1, 5*time.Second)
	wantAt := time.Date(2026, 3, 8, 7, 30, 0, 0, time.UTC)
	assertTimeSequence(t, handler.ats(), []time.Time{wantAt})
}

// TestSchedulerDSTCatchUpAcrossTransition runs a high-frequency job through
// the New York spring jump with CatchUpAllWithLimit and checks the engine
// executes exactly the canonical slots produced by the cron calculator.
func TestSchedulerDSTCatchUpAcrossTransition(t *testing.T) {
	ctx := context.Background()
	loc, err := time.LoadLocation("America/New_York")
	if err != nil {
		t.Fatal(err)
	}
	start := time.Date(2026, 3, 8, 4, 0, 0, 0, time.UTC) // 00:00 EST
	end := time.Date(2026, 3, 8, 9, 0, 0, 0, time.UTC)   // 05:00 EDT

	reference, err := cron.NewSchedule("*/30 * * * *", loc, cron.GapShift)
	if err != nil {
		t.Fatal(err)
	}
	wantSlots := reference.SlotsBetween(start, end)
	if len(wantSlots) < 8 {
		t.Fatalf("expected many canonical slots across DST day, got %d: %+v", len(wantSlots), wantSlots)
	}
	wantAts := make([]time.Time, len(wantSlots))
	for i, slot := range wantSlots {
		wantAts[i] = slot.At
	}

	clock := NewVirtualClock(start)
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "dst-catchup")
	mustAddJob(t, ctx, scheduler, &Job{
		ID: "dst-catch-job", CronExpr: "*/30 * * * *", Timezone: "America/New_York",
		Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 1000, Enabled: true,
	})
	clock.Set(end)
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitForCalls(t, handler, len(wantAts), 10*time.Second)
	assertTimeSequence(t, handler.ats(), wantAts)

	// Every slot key has a completed lease and no key was duplicated.
	slotLeases, err := leases.ListSlots(ctx, "dst-catch-job")
	if err != nil {
		t.Fatal(err)
	}
	if len(slotLeases) != len(wantAts) {
		t.Fatalf("lease rows = %d; want %d", len(slotLeases), len(wantAts))
	}
}
