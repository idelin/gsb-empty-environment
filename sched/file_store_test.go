package sched

import (
	"context"
	"testing"
	"time"
)

// TestFileJobStoreCrashRecovery simulates a scheduler crash during downtime:
// the durable JSON job store (including the watermark) is reopened by a brand
// new Scheduler, which then generates and claims the exact missed slots under
// CatchUpAllWithLimit.
func TestFileJobStoreCrashRecovery(t *testing.T) {
	ctx := context.Background()
	dir := t.TempDir()

	clock := NewVirtualClock(time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC))
	store1, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	leases := NewMemoryLeaseStore() // shared lease backend survives the scheduler restart
	handler1 := newScriptedHandler(nil)
	scheduler1 := newTestScheduler(t, clock, store1, leases, handler1, "crash-1")

	job := &Job{
		ID: "crash-recovery", CronExpr: "*/30 * * * *", Timezone: "UTC",
		Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 100,
		Enabled: true,
	}
	mustAddJob(t, ctx, scheduler1, job)

	// The platform is down for 2h15m: the virtual clock advances without any
	// Tick (scheduler1 effectively crashes and never processes the backlog).
	clock.Advance(2*time.Hour + 15*time.Minute) // 11:15
	scheduler1.Close()

	// A replacement replica starts: it reopens the durable store from disk.
	store2, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	handler2 := newScriptedHandler(nil)
	scheduler2 := newTestScheduler(t, clock, store2, leases, handler2, "crash-2")

	report, err := scheduler2.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	jr := report.Jobs[0]
	if jr.SlotCount != 4 {
		t.Fatalf("recovered SlotCount = %d; want 4", jr.SlotCount)
	}
	want := []time.Time{
		time.Date(2026, 5, 1, 9, 30, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 10, 0, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 10, 30, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 11, 0, 0, 0, time.UTC),
	}
	assertTimeSequence(t, jr.Dispatched, want)
	waitForCalls(t, handler2, 4, 5*time.Second)
	assertTimeSequence(t, handler2.ats(), want)
	waitIdle(t, scheduler2, 5*time.Second)

	// Watermark and configuration were persisted and survive another reopen.
	reloaded, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	saved, err := reloaded.GetJob(ctx, "crash-recovery")
	if err != nil {
		t.Fatal(err)
	}
	if saved == nil {
		t.Fatal("job missing after reload")
	}
	if !saved.State.Watermark.Equal(want[3]) {
		t.Fatalf("persisted watermark = %s; want %s", saved.State.Watermark, want[3])
	}
	if saved.Misfire != MisfireCatchUpAllWithLimit || saved.CatchUpLimit != 100 {
		t.Fatalf("policy not persisted: %+v", saved)
	}
	if !saved.Enabled {
		t.Fatal("enabled flag not persisted")
	}

	// A third replica recovering at the same instant finds the slots already
	// completed in the lease store and executes nothing.
	store3, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	handler3 := newScriptedHandler(nil)
	scheduler3 := newTestScheduler(t, clock, store3, leases, handler3, "crash-3")
	report3, err := scheduler3.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	// Watermark is already 11:00 and clock is 11:15, so the window is empty;
	// even if a stale view regenerated slots, completed leases would block them.
	for _, jr3 := range report3.Jobs {
		for _, skip := range jr3.Skipped {
			if skip.Reason == "slot_completed" {
				t.Logf("stale replica correctly blocked by completed lease: %s", skip.At)
			}
		}
	}
	assertNoCalls(t, handler3, "all recovered slots already executed")
}

// TestFileJobStoreAtomicWriteAndList exercises basic persistence CRUD.
func TestFileJobStoreAtomicWriteAndList(t *testing.T) {
	ctx := context.Background()
	dir := t.TempDir()
	store, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	job := &Job{ID: "a", CronExpr: "* * * * *", Enabled: true, Concurrency: ConcurrencyAllow, Misfire: MisfireSkipAll}
	job.Normalize()
	if err := store.SaveJob(ctx, job); err != nil {
		t.Fatal(err)
	}
	job2 := &Job{ID: "b", CronExpr: "0 0 * * *", Enabled: false}
	job2.Normalize()
	if err := store.SaveJob(ctx, job2); err != nil {
		t.Fatal(err)
	}

	reopened, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	jobs, err := reopened.ListJobs(ctx)
	if err != nil {
		t.Fatal(err)
	}
	if len(jobs) != 2 || jobs[0].ID != "a" || jobs[1].ID != "b" {
		t.Fatalf("ListJobs after reopen = %+v", jobs)
	}
	if wm, err := reopened.AdvanceWatermark(ctx, "a", time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)); err != nil || wm.Day() != 1 {
		t.Fatalf("AdvanceWatermark = %s err=%v", wm, err)
	}
	if err := reopened.DeleteJob(ctx, "b"); err != nil {
		t.Fatal(err)
	}
	reopened2, err := NewFileJobStore(dir)
	if err != nil {
		t.Fatal(err)
	}
	jobs, _ = reopened2.ListJobs(ctx)
	if len(jobs) != 1 || jobs[0].ID != "a" {
		t.Fatalf("after delete + reopen jobs = %+v", jobs)
	}
}
