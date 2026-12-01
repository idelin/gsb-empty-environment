package sched

import (
	"context"
	"fmt"
	"sort"
	"sync"
	"testing"
	"time"

	"prescreen.local/ps-59d261043b/cron"
)

type callRecord struct {
	jobID  string
	at     time.Time
	ctxErr error
}

// scriptedHandler records invocations and optionally blocks every call on gate
// until the gate channel closes or the call context is cancelled.
type scriptedHandler struct {
	mu      sync.Mutex
	calls   []callRecord
	started chan struct{}
	gate    <-chan struct{}
}

func newScriptedHandler(gate <-chan struct{}) *scriptedHandler {
	return &scriptedHandler{started: make(chan struct{}, 128), gate: gate}
}

func (h *scriptedHandler) Handle(ctx context.Context, job *Job, slot cron.Slot) error {
	h.mu.Lock()
	idx := len(h.calls)
	h.calls = append(h.calls, callRecord{jobID: job.ID, at: slot.At})
	h.mu.Unlock()

	select {
	case h.started <- struct{}{}:
	default:
	}

	if h.gate != nil {
		select {
		case <-h.gate:
		case <-ctx.Done():
		}
	}

	h.mu.Lock()
	h.calls[idx].ctxErr = ctx.Err()
	h.mu.Unlock()
	return nil
}

func (h *scriptedHandler) snapshot() []callRecord {
	h.mu.Lock()
	defer h.mu.Unlock()
	return append([]callRecord(nil), h.calls...)
}

func (h *scriptedHandler) ats() []time.Time {
	calls := h.snapshot()
	out := make([]time.Time, len(calls))
	for i, call := range calls {
		out[i] = call.at
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Before(out[j]) })
	return out
}

func waitForCalls(t *testing.T, h *scriptedHandler, n int, timeout time.Duration) []callRecord {
	t.Helper()
	deadline := time.Now().Add(timeout)
	for time.Now().Before(deadline) {
		if calls := h.snapshot(); len(calls) >= n {
			return calls
		}
		time.Sleep(2 * time.Millisecond)
	}
	calls := h.snapshot()
	t.Fatalf("timed out waiting for %d handler calls, got %d: %+v", n, len(calls), calls)
	return nil
}

func assertNoCalls(t *testing.T, h *scriptedHandler, why string) {
	t.Helper()
	time.Sleep(30 * time.Millisecond)
	if calls := h.snapshot(); len(calls) != 0 {
		t.Fatalf("expected no handler calls (%s), got %+v", why, calls)
	}
}

func assertCallCount(t *testing.T, h *scriptedHandler, want int) {
	t.Helper()
	time.Sleep(50 * time.Millisecond)
	calls := h.snapshot()
	if len(calls) != want {
		t.Fatalf("handler call count = %d; want %d; calls=%+v", len(calls), want, calls)
	}
}

func waitSignal(t *testing.T, ch <-chan struct{}, timeout time.Duration) {
	t.Helper()
	select {
	case <-ch:
	case <-time.After(timeout):
		t.Fatal("timed out waiting for handler start signal")
	}
}

func waitIdle(t *testing.T, scheduler *Scheduler, timeout time.Duration) {
	t.Helper()
	ctx, cancel := context.WithTimeout(context.Background(), timeout)
	defer cancel()
	if err := scheduler.WaitIdle(ctx); err != nil {
		t.Fatalf("WaitIdle: %v", err)
	}
}

func newTestScheduler(t *testing.T, clock Clock, jobs JobStore, leases LeaseStore, handler Handler, owner string) *Scheduler {
	t.Helper()
	scheduler, err := New(Config{
		Clock:    clock,
		Jobs:     jobs,
		Leases:   leases,
		Handler:  handler,
		OwnerID:  owner,
		LeaseTTL: time.Hour, // virtual-clock tests never expect TTL expiry
	})
	if err != nil {
		t.Fatalf("New scheduler: %v", err)
	}
	t.Cleanup(scheduler.Close)
	return scheduler
}

func mustAddJob(t *testing.T, ctx context.Context, scheduler *Scheduler, job *Job) {
	t.Helper()
	if err := scheduler.AddJob(ctx, job); err != nil {
		t.Fatalf("AddJob(%s): %v", job.ID, err)
	}
}

func assertTimeSequence(t *testing.T, got []time.Time, want []time.Time) {
	t.Helper()
	if len(got) != len(want) {
		t.Fatalf("sequence length = %d (%v); want %d (%v)", len(got), got, len(want), want)
	}
	for i := range want {
		if !got[i].Equal(want[i]) {
			t.Fatalf("sequence[%d] = %s; want %s (full got=%v)", i, got[i], want[i], got)
		}
	}
}

func TestMisfireSkipAllSkipsBacklogAndFiresLiveSlot(t *testing.T) {
	ctx := context.Background()
	base := time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC)
	clock := NewVirtualClock(base)
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "skip-all")

	mustAddJob(t, ctx, scheduler, &Job{
		ID: "skip-job", CronExpr: "*/30 * * * *", Timezone: "UTC",
		Concurrency: ConcurrencyAllow, Misfire: MisfireSkipAll, Enabled: true,
	})

	// Down for 2h15m: missed slots 09:30, 10:00, 10:30, 11:00.
	clock.Advance(2*time.Hour + 15*time.Minute)
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	jr := report.Jobs[0]
	if jr.SlotCount != 4 {
		t.Fatalf("SlotCount = %d; want 4", jr.SlotCount)
	}
	if len(jr.Dispatched) != 0 {
		t.Fatalf("SkipAll recovery dispatched %v; want none", jr.Dispatched)
	}
	if !jr.Watermark.Equal(base.Add(2 * time.Hour)) {
		t.Fatalf("watermark = %s; want 11:00", jr.Watermark)
	}
	assertNoCalls(t, handler, "SkipAll backlog")

	// The next single due window is a normal live trigger.
	clock.Advance(30*time.Minute + 30*time.Second) // 11:30:30
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitForCalls(t, handler, 1, 5*time.Second)
	assertTimeSequence(t, handler.ats(), []time.Time{time.Date(2026, 5, 1, 11, 30, 0, 0, time.UTC)})
}

func TestMisfireFireOnceNowFiresLatestMissedSlot(t *testing.T) {
	ctx := context.Background()
	base := time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC)
	clock := NewVirtualClock(base)
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)
	scheduler := newTestScheduler(t, clock, jobs, leases, handler, "fire-once")

	mustAddJob(t, ctx, scheduler, &Job{
		ID: "fire-job", CronExpr: "*/30 * * * *", Timezone: "UTC",
		Concurrency: ConcurrencyAllow, Misfire: MisfireFireOnceNow, Enabled: true,
	})

	clock.Advance(2*time.Hour + 15*time.Minute) // 11:15
	report, err := scheduler.Tick(ctx)
	if err != nil {
		t.Fatal(err)
	}
	jr := report.Jobs[0]
	assertTimeSequence(t, jr.Dispatched, []time.Time{time.Date(2026, 5, 1, 11, 0, 0, 0, time.UTC)})
	waitForCalls(t, handler, 1, 5*time.Second)
	assertTimeSequence(t, handler.ats(), []time.Time{time.Date(2026, 5, 1, 11, 0, 0, 0, time.UTC)})

	clock.Advance(30*time.Minute + 30*time.Second) // 11:30:30
	if _, err := scheduler.Tick(ctx); err != nil {
		t.Fatal(err)
	}
	waitForCalls(t, handler, 2, 5*time.Second)
	assertTimeSequence(t, handler.ats(), []time.Time{
		time.Date(2026, 5, 1, 11, 0, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 11, 30, 0, 0, time.UTC),
	})
}

func TestMisfireCatchUpAllWithLimitBatches(t *testing.T) {
	ctx := context.Background()
	base := time.Date(2026, 5, 1, 9, 0, 0, 0, time.UTC)
	missed := []time.Time{
		time.Date(2026, 5, 1, 9, 30, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 10, 0, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 10, 30, 0, 0, time.UTC),
		time.Date(2026, 5, 1, 11, 0, 0, 0, time.UTC),
	}

	t.Run("limit covers full backlog", func(t *testing.T) {
		clock := NewVirtualClock(base)
		jobs := NewMemoryJobStore()
		leases := NewMemoryLeaseStore()
		handler := newScriptedHandler(nil)
		scheduler := newTestScheduler(t, clock, jobs, leases, handler, "catchup-all")
		mustAddJob(t, ctx, scheduler, &Job{
			ID: "catch-job", CronExpr: "*/30 * * * *", Timezone: "UTC",
			Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 100, Enabled: true,
		})
		clock.Advance(2*time.Hour + 15*time.Minute)
		if _, err := scheduler.Tick(ctx); err != nil {
			t.Fatal(err)
		}
		waitForCalls(t, handler, 4, 5*time.Second)
		assertTimeSequence(t, handler.ats(), missed)
		slotLeases, err := leases.ListSlots(ctx, "catch-job")
		if err != nil {
			t.Fatal(err)
		}
		if len(slotLeases) != 4 {
			t.Fatalf("lease records = %d; want 4", len(slotLeases))
		}
		for _, lease := range slotLeases {
			if lease.Status != SlotCompleted {
				t.Fatalf("lease %s status = %v; want completed", lease.Key, lease.Status)
			}
		}
	})

	t.Run("limit 2 drains oldest batches across ticks", func(t *testing.T) {
		clock := NewVirtualClock(base)
		jobs := NewMemoryJobStore()
		leases := NewMemoryLeaseStore()
		handler := newScriptedHandler(nil)
		scheduler := newTestScheduler(t, clock, jobs, leases, handler, "catchup-batch")
		mustAddJob(t, ctx, scheduler, &Job{
			ID: "batch-job", CronExpr: "*/30 * * * *", Timezone: "UTC",
			Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 2, Enabled: true,
		})
		clock.Advance(2*time.Hour + 15*time.Minute) // still 11:15 for all ticks

		report1, err := scheduler.Tick(ctx)
		if err != nil {
			t.Fatal(err)
		}
		assertTimeSequence(t, report1.Jobs[0].Dispatched, missed[:2])
		waitForCalls(t, handler, 2, 5*time.Second)
		assertTimeSequence(t, handler.ats(), missed[:2])

		report2, err := scheduler.Tick(ctx)
		if err != nil {
			t.Fatal(err)
		}
		assertTimeSequence(t, report2.Jobs[0].Dispatched, missed[2:])
		waitForCalls(t, handler, 4, 5*time.Second)
		assertTimeSequence(t, handler.ats(), missed)
	})

	t.Run("limit 1 drains one slot per tick", func(t *testing.T) {
		clock := NewVirtualClock(base)
		jobs := NewMemoryJobStore()
		leases := NewMemoryLeaseStore()
		handler := newScriptedHandler(nil)
		scheduler := newTestScheduler(t, clock, jobs, leases, handler, "catchup-one")
		mustAddJob(t, ctx, scheduler, &Job{
			ID: "one-job", CronExpr: "*/30 * * * *", Timezone: "UTC",
			Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 1, Enabled: true,
		})
		clock.Advance(2*time.Hour + 15*time.Minute)
		for i := 0; i < 4; i++ {
			if _, err := scheduler.Tick(ctx); err != nil {
				t.Fatal(err)
			}
			waitForCalls(t, handler, i+1, 5*time.Second)
		}
		assertTimeSequence(t, handler.ats(), missed)
	})
}

func TestMemoryLeaseClaimAtomicUniqueKey(t *testing.T) {
	ctx := context.Background()
	store := NewMemoryLeaseStore()
	key := SlotKey{JobID: "contend", ScheduledAt: time.Date(2026, 6, 15, 10, 0, 0, 0, time.UTC)}
	now := key.ScheduledAt

	const contenders = 64
	var wg sync.WaitGroup
	var winnerMu sync.Mutex
	var winners []string
	for i := 0; i < contenders; i++ {
		wg.Add(1)
		go func(i int) {
			defer wg.Done()
			lease, won, err := store.ClaimSlot(ctx, key, fmt.Sprintf("owner-%d", i), time.Minute, now)
			if err != nil {
				t.Errorf("ClaimSlot: %v", err)
				return
			}
			if won {
				winnerMu.Lock()
				winners = append(winners, lease.Owner)
				winnerMu.Unlock()
			}
		}(i)
	}
	wg.Wait()
	if len(winners) != 1 {
		t.Fatalf("expected exactly 1 atomic winner, got %d: %v", len(winners), winners)
	}

	// An active unexpired lease blocks every other owner.
	if _, won, err := store.ClaimSlot(ctx, key, "owner-other", time.Minute, now); err != nil || won {
		t.Fatalf("re-claim of active lease: won=%v err=%v", won, err)
	}

	// Completed slots are never claimable again.
	lease, err := store.GetSlot(ctx, key)
	if err != nil || lease == nil {
		t.Fatalf("GetSlot: lease=%v err=%v", lease, err)
	}
	if err := store.CompleteSlot(ctx, key, lease.Token); err != nil {
		t.Fatalf("CompleteSlot: %v", err)
	}
	if _, won, err := store.ClaimSlot(ctx, key, "owner-again", time.Minute, now); err != nil || won {
		t.Fatalf("claim after completion: won=%v err=%v", won, err)
	}

	// A claimed-but-not-completed lease becomes reclaimable after TTL expiry;
	// the re-claim bumps Attempts and issues a fresh token.
	expiryKey := SlotKey{JobID: "contend-expiry", ScheduledAt: key.ScheduledAt}
	first, won, err := store.ClaimSlot(ctx, expiryKey, "owner-a", time.Minute, now)
	if err != nil || !won || first.Attempts != 1 {
		t.Fatalf("initial expiry-key claim: lease=%+v won=%v err=%v", first, won, err)
	}
	if _, won, err := store.ClaimSlot(ctx, expiryKey, "owner-b", time.Minute, now.Add(30*time.Second)); err != nil || won {
		t.Fatalf("claim within TTL must lose: won=%v err=%v", won, err)
	}
	reclaimed, won, err := store.ClaimSlot(ctx, expiryKey, "owner-b", time.Minute, now.Add(2*time.Minute))
	if err != nil || !won || reclaimed.Attempts != 2 {
		t.Fatalf("expired reclaim: lease=%+v won=%v err=%v", reclaimed, won, err)
	}
	if reclaimed.Owner != "owner-b" || reclaimed.Token == first.Token {
		t.Fatalf("reclaim should change owner/token: first=%+v reclaimed=%+v", first, reclaimed)
	}
	if err := store.CompleteSlot(ctx, expiryKey, reclaimed.Token); err != nil {
		t.Fatalf("complete reclaimed lease: %v", err)
	}
}

func TestMultiReplicaCompetingTicksExecuteSlotOnce(t *testing.T) {
	ctx := context.Background()
	base := time.Date(2026, 6, 15, 10, 0, 0, 0, time.UTC)
	clock := NewVirtualClock(base)
	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)

	seed := newTestScheduler(t, clock, jobs, leases, handler, "seed")
	mustAddJob(t, ctx, seed, &Job{
		ID: "race-job", CronExpr: "* * * * *", Timezone: "UTC",
		Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 100, Enabled: true,
	})

	const replicas = 4
	schedulers := make([]*Scheduler, 0, replicas)
	for i := 0; i < replicas; i++ {
		schedulers = append(schedulers, newTestScheduler(t, clock, jobs, leases, handler, fmt.Sprintf("replica-%d", i)))
	}

	// 10:03:30 -> slots 10:01, 10:02, 10:03 are outstanding.
	clock.Advance(3*time.Minute + 30*time.Second)

	var wg sync.WaitGroup
	errCh := make(chan error, replicas)
	for _, scheduler := range schedulers {
		wg.Add(1)
		go func(scheduler *Scheduler) {
			defer wg.Done()
			_, err := scheduler.Tick(ctx)
			errCh <- err
		}(scheduler)
	}
	wg.Wait()
	close(errCh)
	for err := range errCh {
		if err != nil {
			t.Fatalf("concurrent Tick: %v", err)
		}
	}

	calls := waitForCalls(t, handler, 3, 5*time.Second)
	if len(calls) != 3 {
		t.Fatalf("handler invocations = %d; want exactly 3 (one per slot), calls=%+v", len(calls), calls)
	}
	want := []time.Time{
		time.Date(2026, 6, 15, 10, 1, 0, 0, time.UTC),
		time.Date(2026, 6, 15, 10, 2, 0, 0, time.UTC),
		time.Date(2026, 6, 15, 10, 3, 0, 0, time.UTC),
	}
	assertTimeSequence(t, handler.ats(), want)

	slotLeases, err := leases.ListSlots(ctx, "race-job")
	if err != nil {
		t.Fatal(err)
	}
	if len(slotLeases) != 3 {
		t.Fatalf("lease rows = %d; want 3 unique keys", len(slotLeases))
	}
	for _, lease := range slotLeases {
		if lease.Status != SlotCompleted {
			t.Fatalf("lease %s owned by %s status=%v; want completed", lease.Key, lease.Owner, lease.Status)
		}
	}
}

func TestRunLoopDispatchesDueJob(t *testing.T) {
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	jobs := NewMemoryJobStore()
	leases := NewMemoryLeaseStore()
	handler := newScriptedHandler(nil)

	now := time.Now().UTC()
	job := &Job{
		ID: "run-loop", CronExpr: "* * * * *", Timezone: "UTC",
		Concurrency: ConcurrencyAllow, Misfire: MisfireCatchUpAllWithLimit, CatchUpLimit: 10,
		Enabled: true, CreatedAt: now, UpdatedAt: now,
	}
	job.Normalize()
	job.State.Watermark = now.Add(-90 * time.Second)
	if err := jobs.SaveJob(ctx, job); err != nil {
		t.Fatal(err)
	}

	scheduler, err := New(Config{Clock: SystemClock{}, Jobs: jobs, Leases: leases, Handler: handler, OwnerID: "run-loop-owner"})
	if err != nil {
		t.Fatal(err)
	}
	go func() { _ = scheduler.Run(ctx, 20*time.Millisecond) }()

	waitSignal(t, handler.started, 3*time.Second)
	cancel()
	scheduler.Close()
}
