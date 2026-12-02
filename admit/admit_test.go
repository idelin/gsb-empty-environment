package admit_test

import (
	"context"
	"errors"
	"fmt"
	"math/rand"
	"runtime"
	"sync"
	"sync/atomic"
	"testing"
	"time"

	"prescreen.local/ps-d6cc08b3c6/admit"
)

const (
	tKB = uint64(1024)
	tMB = uint64(1 << 20)
)

// fakeClock is a controllable clock for deterministic aging tests.
type fakeClock struct {
	t time.Time
}

func (c *fakeClock) now() time.Time          { return c.t }
func (c *fakeClock) advance(d time.Duration) { c.t = c.t.Add(d) }

func newTestManager(t *testing.T, gpuTotal, minBlock, hostCap uint64, clk *fakeClock) *admit.Manager {
	t.Helper()
	cfg := admit.Config{
		GpuTotalBytes:    gpuTotal,
		GpuMinBlockBytes: minBlock,
		HostSwapCapacity: hostCap,
	}
	if clk != nil {
		cfg.Clock = clk.now
		cfg.AgingInterval = time.Second
	}
	m, err := admit.NewManager(cfg)
	if err != nil {
		t.Fatalf("NewManager: %v", err)
	}
	t.Cleanup(func() {
		if err := m.Verify(); err != nil {
			t.Errorf("final manager invariant check failed: %v", err)
		}
	})
	return m
}

func mustAdmit(t *testing.T, m *admit.Manager, req admit.Request) admit.Job {
	t.Helper()
	job, err := m.Admit(req)
	if err != nil {
		t.Fatalf("Admit(%s) unexpected error: %v", req.ID, err)
	}
	return job
}

func mustGet(t *testing.T, m *admit.Manager, id string) admit.Job {
	t.Helper()
	job, ok := m.GetJob(id)
	if !ok {
		t.Fatalf("job %s not found", id)
	}
	return job
}

func swapOutIDs(events []admit.Event) []string {
	var ids []string
	for _, ev := range events {
		if ev.Type == admit.EvtSwapOut {
			ids = append(ids, ev.JobID)
		}
	}
	return ids
}

func admittedVictims(events []admit.Event, jobID string) []string {
	for _, ev := range events {
		if ev.Type == admit.EvtAdmitted && ev.JobID == jobID {
			return ev.VictimIDs
		}
	}
	return nil
}

func restoredIDs(events []admit.Event) []string {
	var ids []string
	for _, ev := range events {
		if ev.Type == admit.EvtRestored {
			ids = append(ids, ev.JobID)
		}
	}
	return ids
}

// TestDirectAdmission verifies the happy path and basic accounting.
func TestDirectAdmission(t *testing.T) {
	m := newTestManager(t, 16*tKB, tKB, 1*tMB, nil)
	job := mustAdmit(t, m, admit.Request{ID: "online-1", TenantID: "online", Priority: 10, MemBytes: 4 * tKB})
	if job.Addr != 0 || job.Order != 2 || job.BlockSize != 4*tKB || job.State != admit.StateRunning {
		t.Fatalf("unexpected job record: %+v", job)
	}
	st := m.Stats()
	if st.Running != 1 || st.GPUAllocatedBytes != 4*tKB || st.HostUsed != 0 || st.Admitted != 1 {
		t.Fatalf("unexpected stats: %+v", st)
	}
	if err := m.Complete("online-1"); err != nil {
		t.Fatalf("complete: %v", err)
	}
	st = m.Stats()
	if st.Finished != 1 || st.Running != 0 || st.GPUAllocatedBytes != 0 {
		t.Fatalf("after complete stats wrong: %+v", st)
	}
	if err := m.Complete("online-1"); !errors.Is(err, admit.ErrJobNotRunning) {
		t.Fatalf("double complete: want ErrJobNotRunning, got %v", err)
	}
	if _, err := m.Admit(admit.Request{ID: "online-1", MemBytes: tKB}); !errors.Is(err, admit.ErrJobExists) {
		t.Fatalf("duplicate id: want ErrJobExists, got %v", err)
	}
}

// TestMinimalVictimSetSelection fills a 32KiB pool with sixteen 2KiB jobs
// (two per 4KiB target slot). The planner must pick the unique cheapest slot
// pair (minimum cardinality ties, then lowest sunk run cost) and preempt
// exactly those two jobs, then place the newcomer in the freed slot.
func TestMinimalVictimSetSelection(t *testing.T) {
	m := newTestManager(t, 32*tKB, tKB, 1*tMB, nil)
	for i := 0; i < 16; i++ {
		cost := uint64(100)
		if i == 6 || i == 7 { // slot 3 [12KiB,16KiB): cheapest pair
			cost = 1
		}
		mustAdmit(t, m, admit.Request{
			ID:       fmt.Sprintf("p%d", i),
			TenantID: "batch",
			Priority: 1,
			MemBytes: 2 * tKB,
			RunCost:  cost,
		})
	}

	high := mustAdmit(t, m, admit.Request{
		ID: "high-4k", TenantID: "online", Priority: 10, MemBytes: 4 * tKB,
	})
	if high.Addr != 12*tKB {
		t.Fatalf("high request addr=%d want %d (chosen cheapest slot)", high.Addr, 12*tKB)
	}
	if got := admittedVictims(m.Events(), "high-4k"); !equalStrings(got, []string{"p6", "p7"}) {
		t.Fatalf("victims=%v want [p6 p7]", got)
	}
	for _, id := range []string{"p6", "p7"} {
		if j := mustGet(t, m, id); j.State != admit.StateSwapped {
			t.Fatalf("%s state=%s want swapped", id, j.State)
		}
	}
	for _, id := range []string{"p0", "p1", "p2", "p3", "p4", "p5", "p8", "p9", "p10", "p11", "p12", "p13", "p14", "p15"} {
		if j := mustGet(t, m, id); j.State != admit.StateRunning {
			t.Fatalf("%s state=%s want running", id, j.State)
		}
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("verify: %v", err)
	}
}

// TestPreemptionPriorityProtection ensures jobs with priority >= the
// newcomer are never selected, and deterministic tie-breaks pick the lowest
// priority footprint.
func TestPreemptionPriorityProtection(t *testing.T) {
	m := newTestManager(t, 16*tKB, tKB, 1*tMB, nil)
	mustAdmit(t, m, admit.Request{ID: "lo1", Priority: 1, MemBytes: 4 * tKB, RunCost: 100})
	mustAdmit(t, m, admit.Request{ID: "hi", Priority: 20, MemBytes: 4 * tKB, RunCost: 0})
	mustAdmit(t, m, admit.Request{ID: "lo2", Priority: 1, MemBytes: 4 * tKB, RunCost: 1})
	mustAdmit(t, m, admit.Request{ID: "lo3", Priority: 1, MemBytes: 4 * tKB, RunCost: 100})

	h := mustAdmit(t, m, admit.Request{ID: "h10", Priority: 10, MemBytes: 4 * tKB})
	if h.Addr != 8*tKB {
		t.Fatalf("h10 addr=%d want 8KiB (lo2 cheapest feasible)", h.Addr)
	}
	if j := mustGet(t, m, "lo2"); j.State != admit.StateSwapped {
		t.Fatalf("lo2 should be swapped")
	}
	if j := mustGet(t, m, "hi"); j.State != admit.StateRunning {
		t.Fatalf("hi (priority 20) must remain running")
	}

	h2 := mustAdmit(t, m, admit.Request{ID: "h30", Priority: 30, MemBytes: 4 * tKB})
	if h2.Addr != 0 {
		t.Fatalf("h30 addr=%d want 0 (lo1 wins priority/cost/slot tie)", h2.Addr)
	}
	if j := mustGet(t, m, "lo1"); j.State != admit.StateSwapped {
		t.Fatalf("lo1 should be swapped by h30")
	}
	if j := mustGet(t, m, "hi"); j.State != admit.StateRunning {
		t.Fatalf("hi must still be protected even by priority 30? no: 20<30 so it is candidate, but policy prefers p1 slots")
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("verify: %v", err)
	}
}

// TestNestedPreemptionChain builds a two-round chain: a priority-5 request
// is admitted by evicting a cheap 16KiB group, then a priority-9 request
// evicts that priority-5 job itself because it is the single occupant of the
// only minimum-cardinality 16KiB slot. Event order must show the nested
// swap chain and accounting must stay consistent.
func TestNestedPreemptionChain(t *testing.T) {
	m := newTestManager(t, 32*tKB, tKB, 128*tKB, nil)
	for i := 0; i < 8; i++ {
		cost := uint64(100)
		if i < 4 {
			cost = 1 // group L0..L3 at [0,16KiB) is the cheap group
		}
		mustAdmit(t, m, admit.Request{
			ID: fmt.Sprintf("L%d", i), TenantID: "batch", Priority: 1,
			MemBytes: 4 * tKB, RunCost: cost,
		})
	}

	p5 := mustAdmit(t, m, admit.Request{ID: "P5", TenantID: "online", Priority: 5, MemBytes: 16 * tKB})
	if p5.Addr != 0 {
		t.Fatalf("P5 addr=%d want 0", p5.Addr)
	}
	if got := admittedVictims(m.Events(), "P5"); !equalStrings(got, []string{"L0", "L1", "L2", "L3"}) {
		t.Fatalf("P5 victims=%v want L0..L3", got)
	}

	p9 := mustAdmit(t, m, admit.Request{ID: "P9", TenantID: "online", Priority: 9, MemBytes: 16 * tKB})
	if p9.Addr != 0 {
		t.Fatalf("P9 addr=%d want 0 (nested takeover of P5 block)", p9.Addr)
	}
	if got := admittedVictims(m.Events(), "P9"); !equalStrings(got, []string{"P5"}) {
		t.Fatalf("P9 victims=%v want [P5]", got)
	}

	wantSwapOrder := []string{"L0", "L1", "L2", "L3", "P5"}
	if got := swapOutIDs(m.Events()); !equalStrings(got, wantSwapOrder) {
		t.Fatalf("swap-out order=%v want %v", got, wantSwapOrder)
	}

	for _, id := range []string{"L0", "L1", "L2", "L3", "P5"} {
		j := mustGet(t, m, id)
		if j.State != admit.StateSwapped {
			t.Fatalf("%s state=%s want swapped", id, j.State)
		}
	}
	if p5Now := mustGet(t, m, "P5"); p5Now.PreemptCount != 1 {
		t.Fatalf("P5 PreemptCount=%d want 1", p5Now.PreemptCount)
	}
	for _, id := range []string{"L4", "L5", "L6", "L7"} {
		j := mustGet(t, m, id)
		if j.State != admit.StateRunning {
			t.Fatalf("%s state=%s want running", id, j.State)
		}
	}
	st := m.Stats()
	if st.HostUsed != 32*tKB { // L0..L3 = 16KiB + P5 = 16KiB
		t.Fatalf("host used=%d want %d", st.HostUsed, 32*tKB)
	}
	if st.PreemptionVictims != 5 || st.SwapOuts != 5 {
		t.Fatalf("victim counters wrong: %+v", st)
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("nested chain verify: %v", err)
	}
}

// TestAgingAntiStarvationRestore proves that a long-waiting low-priority
// swapped job is restored before a shorter-waiting higher-priority one once
// memory opens, and that the whole swapped set eventually converges with no
// leaks.
func TestAgingAntiStarvationRestore(t *testing.T) {
	clk := &fakeClock{t: time.Unix(1_700_000_000, 0)}
	t0 := clk.t
	m := newTestManager(t, 64*tKB, tKB, 1<<20, clk)

	// Sixteen 4KiB jobs fill the 64KiB pool sequentially.
	for i := 0; i < 16; i++ {
		cost := uint64(100)
		if i == 0 || i == 14 || i == 15 {
			cost = 1 // J0 is the globally cheapest slot at t0
		}
		mustAdmit(t, m, admit.Request{
			ID: fmt.Sprintf("J%d", i), TenantID: "batch", Priority: 1,
			MemBytes: 4 * tKB, RunCost: cost,
		})
	}

	// t0: H0 (priority 10) preempts the cheapest single slot: J0 at 0.
	h0 := mustAdmit(t, m, admit.Request{ID: "H0", TenantID: "online", Priority: 10, MemBytes: 4 * tKB})
	if h0.Addr != 0 {
		t.Fatalf("H0 addr=%d want 0", h0.Addr)
	}
	if j := mustGet(t, m, "J0"); j.State != admit.StateSwapped || !j.SwappedAt.Equal(t0) {
		t.Fatalf("J0 should be swapped at t0: %+v", j)
	}

	// t0+10s: Y (priority 5, 8KiB) needs an order-3 slot. Slot 7 holds the
	// cheap pair J14/J15 and is the minimum-cost feasible slot.
	clk.advance(10 * time.Second)
	y := mustAdmit(t, m, admit.Request{ID: "Y", TenantID: "batch", Priority: 5, MemBytes: 8 * tKB})
	if y.Addr != 56*tKB {
		t.Fatalf("Y addr=%d want 56KiB (slot 7)", y.Addr)
	}
	for _, id := range []string{"J14", "J15"} {
		if j := mustGet(t, m, id); j.State != admit.StateSwapped || !j.SwappedAt.Equal(t0.Add(10*time.Second)) {
			t.Fatalf("%s swapped timing/state wrong: %+v", id, j)
		}
	}

	// t0+12s: H1 (priority 20, 8KiB) finds slot 7 occupied by the single
	// 8KiB job Y (cardinality 1) versus two-job slots elsewhere, so Y is
	// nested-preempted despite its higher base priority.
	clk.advance(2 * time.Second)
	h1 := mustAdmit(t, m, admit.Request{ID: "H1", TenantID: "online", Priority: 20, MemBytes: 8 * tKB})
	if h1.Addr != 56*tKB {
		t.Fatalf("H1 addr=%d want 56KiB", h1.Addr)
	}
	if j := mustGet(t, m, "Y"); j.State != admit.StateSwapped || !j.SwappedAt.Equal(t0.Add(12*time.Second)) {
		t.Fatalf("Y should be swapped at t0+12: %+v", j)
	}

	// t0+20s: complete J13 at 52KiB, leaving one isolated 4KiB hole. The
	// aging order is J0 (eff 1+20=21) > Y (eff 5+8=13) > J14/J15 (eff 11).
	clk.advance(8 * time.Second)
	if err := m.Complete("J13"); err != nil {
		t.Fatalf("complete J13: %v", err)
	}
	j0 := mustGet(t, m, "J0")
	if j0.State != admit.StateRunning || j0.Addr != 52*tKB {
		t.Fatalf("J0 should be aged-restored into the 52KiB hole: %+v", j0)
	}
	yNow := mustGet(t, m, "Y")
	if yNow.State != admit.StateSwapped {
		t.Fatalf("Y (8KiB) cannot fit the 4KiB hole yet")
	}

	// A follow-up reclaim at the same instant reports the failed candidates
	// in aging order: Y before J14/J15.
	rep := m.ReclaimAt(clk.now())
	if len(rep.Restored) != 0 {
		t.Fatalf("second reclaim should restore nothing, got %v", rep.Restored)
	}
	if len(rep.Unable) < 1 || rep.Unable[0] != "Y" {
		t.Fatalf("unable order=%v want Y first (aging order)", rep.Unable)
	}

	restores := restoredIDs(m.Events())
	if len(restores) == 0 || restores[0] != "J0" {
		t.Fatalf("first restore event=%v want J0 (aging over priority)", restores)
	}

	// Drain the system: keep completing running jobs and reclaiming with
	// advancing clock until every job is finished.
	for round := 0; round < 500; round++ {
		clk.advance(time.Second)
		jobs := m.ListJobs()
		allFinished := true
		var next string
		for _, j := range jobs {
			if j.State != admit.StateFinished {
				allFinished = false
				if j.State == admit.StateRunning && next == "" {
					next = j.ID
				}
			}
		}
		if allFinished {
			break
		}
		if next != "" {
			if err := m.Complete(next); err != nil {
				t.Fatalf("drain complete %s: %v", next, err)
			}
		}
		m.ReclaimAt(clk.now())
	}

	st := m.Stats()
	if st.Running != 0 || st.Swapped != 0 || st.Finished != 19 {
		t.Fatalf("drain stats wrong: %+v", st)
	}
	if st.GPUAllocatedBytes != 0 || st.HostUsed != 0 {
		t.Fatalf("leak after drain: gpu=%d host=%d", st.GPUAllocatedBytes, st.HostUsed)
	}
	restoredSet := map[string]bool{}
	for _, id := range restoredIDs(m.Events()) {
		restoredSet[id] = true
	}
	for _, id := range []string{"J0", "J14", "J15", "Y"} {
		if !restoredSet[id] {
			t.Fatalf("job %s was never restored by aging reclaim", id)
		}
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("final aging verify: %v", err)
	}
}

// TestHostSwapPoolBoundary exercises the host quota cap: an exact-cap
// swap succeeds, the next preemption is rejected with ErrSwapPoolFull and
// leaves state untouched, and restoring a swapped job recycles quota so a
// later preemption can proceed.
func TestHostSwapPoolBoundary(t *testing.T) {
	m := newTestManager(t, 16*tKB, tKB, 8*tKB, nil)
	for _, id := range []string{"A", "B", "C", "D"} {
		mustAdmit(t, m, admit.Request{ID: id, TenantID: "batch", Priority: 1, MemBytes: 4 * tKB, RunCost: 10})
	}

	h := mustAdmit(t, m, admit.Request{ID: "H", TenantID: "online", Priority: 10, MemBytes: 8 * tKB})
	if h.Addr != 0 || m.Stats().HostUsed != 8*tKB || m.Stats().HostAvailable != 0 {
		t.Fatalf("exact-cap swap setup wrong: job=%+v stats=%+v", h, m.Stats())
	}
	if j := mustGet(t, m, "A"); j.State != admit.StateSwapped {
		t.Fatal("A should be swapped")
	}

	_, err := m.Admit(admit.Request{ID: "H2", TenantID: "online", Priority: 20, MemBytes: 4 * tKB})
	if !errors.Is(err, admit.ErrSwapPoolFull) {
		t.Fatalf("over-cap admit: want ErrSwapPoolFull, got %v", err)
	}
	// Atomic rejection: no new job, no new swap, original state intact.
	if _, ok := m.GetJob("H2"); ok {
		t.Fatal("rejected H2 must not be registered")
	}
	st := m.Stats()
	if st.HostUsed != 8*tKB || st.SwapOuts != 2 || st.Rejections != 1 {
		t.Fatalf("state changed after rejected admit: %+v", st)
	}
	for _, id := range []string{"C", "D", "H"} {
		if j := mustGet(t, m, id); j.State != admit.StateRunning {
			t.Fatalf("%s must still be running after rejection", id)
		}
	}
	if j := mustGet(t, m, "A"); j.PreemptCount != 1 {
		t.Fatalf("A PreemptCount changed by rejected plan: %+v", j)
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("verify after rejected over-cap: %v", err)
	}

	// Complete C frees a 4KiB hole; the auto reclaim restores A (aging/FIFO
	// order before B), releasing 4KiB host quota.
	if err := m.Complete("C"); err != nil {
		t.Fatalf("complete C: %v", err)
	}
	a := mustGet(t, m, "A")
	b := mustGet(t, m, "B")
	if a.State != admit.StateRunning || a.Addr != 8*tKB {
		t.Fatalf("A should be restored into C's hole: %+v", a)
	}
	if b.State != admit.StateSwapped {
		t.Fatalf("B should remain swapped (no room for second 4KiB)")
	}
	if st := m.Stats(); st.HostUsed != 4*tKB {
		t.Fatalf("host used after restore=%d want 4KiB", st.HostUsed)
	}

	// Retry H2: the cheapest feasible slot is now A's slot; swapping A
	// again recycles the released quota up to the cap and H2 is admitted.
	h2 := mustAdmit(t, m, admit.Request{ID: "H2", TenantID: "online", Priority: 20, MemBytes: 4 * tKB})
	if h2.Addr != 8*tKB {
		t.Fatalf("H2 addr=%d want 8KiB", h2.Addr)
	}
	a = mustGet(t, m, "A")
	if a.State != admit.StateSwapped || a.PreemptCount != 2 {
		t.Fatalf("A should be re-preempted (count=2): %+v", a)
	}
	b = mustGet(t, m, "B")
	if b.State != admit.StateSwapped || b.PreemptCount != 1 {
		t.Fatalf("B remains swapped once: %+v", b)
	}
	if st := m.Stats(); st.HostUsed != 8*tKB || st.HostAvailable != 0 {
		t.Fatalf("host should be back at cap: %+v", st)
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("final boundary verify: %v", err)
	}
}

// TestTenantHostQuotaSteersPlan verifies per-tenant swap quotas exclude
// plans that would exceed them and steer selection to other tenants.
func TestTenantHostQuotaSteersPlan(t *testing.T) {
	m := newTestManager(t, 16*tKB, tKB, 1*tMB, nil)
	m.RegisterTenant(admit.Tenant{ID: "a", Priority: 1, HostQuotaBytes: 4 * tKB})

	mustAdmit(t, m, admit.Request{ID: "A1", TenantID: "a", Priority: 1, MemBytes: 4 * tKB})
	mustAdmit(t, m, admit.Request{ID: "A2", TenantID: "a", Priority: 1, MemBytes: 4 * tKB})
	mustAdmit(t, m, admit.Request{ID: "B1", TenantID: "b", Priority: 1, MemBytes: 4 * tKB})
	mustAdmit(t, m, admit.Request{ID: "B2", TenantID: "b", Priority: 1, MemBytes: 4 * tKB})

	h := mustAdmit(t, m, admit.Request{ID: "H", TenantID: "online", Priority: 10, MemBytes: 8 * tKB})
	if h.Addr != 8*tKB {
		t.Fatalf("H addr=%d want 8KiB (tenant-b slot chosen over quota-blocked a slot)", h.Addr)
	}
	for _, id := range []string{"B1", "B2"} {
		if j := mustGet(t, m, id); j.State != admit.StateSwapped {
			t.Fatalf("%s should be swapped", id)
		}
	}
	for _, id := range []string{"A1", "A2"} {
		if j := mustGet(t, m, id); j.State != admit.StateRunning {
			t.Fatalf("%s must keep running under tenant a quota", id)
		}
	}

	h2 := mustAdmit(t, m, admit.Request{ID: "H2", TenantID: "online", Priority: 20, MemBytes: 8 * tKB})
	if h2.Addr != 8*tKB {
		t.Fatalf("H2 addr=%d want 8KiB (takes H's block)", h2.Addr)
	}
	if j := mustGet(t, m, "H"); j.State != admit.StateSwapped {
		t.Fatal("H should be nested-preempted")
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("tenant quota verify: %v", err)
	}
}

// TestConcurrentFragmentationStress runs many goroutine controllers that
// admit, run and complete jobs of varying orders/priorities while a
// background reclaimer restores swapped jobs and a checker continuously
// validates invariants. At the end the pool and host pool must be fully
// drained with zero overlap/leak. Run with -race in CI.
func TestConcurrentFragmentationStress(t *testing.T) {
	m := newTestManager(t, 64*tMB, tMB, 256*tMB, nil)

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	go m.RunReclaimer(ctx, time.Millisecond)

	var verifyErr atomic.Value // stores error
	verifyStop := make(chan struct{})
	var verifyWG sync.WaitGroup
	verifyWG.Add(1)
	go func() {
		defer verifyWG.Done()
		ticker := time.NewTicker(2 * time.Millisecond)
		defer ticker.Stop()
		for {
			select {
			case <-verifyStop:
				return
			case <-ticker.C:
				if err := m.Verify(); err != nil {
					verifyErr.Store(err)
					return
				}
			}
		}
	}()

	const workers = 16
	const jobsPerWorker = 25
	errCh := make(chan error, workers*jobsPerWorker+16)
	var wg sync.WaitGroup
	sizes := []uint64{tMB, 2 * tMB, 4 * tMB, 8 * tMB}

	for w := 0; w < workers; w++ {
		wg.Add(1)
		go func(worker int) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(int64(worker + 101)))
			for i := 0; i < jobsPerWorker; i++ {
				id := fmt.Sprintf("w%d-j%d", worker, i)
				req := admit.Request{
					ID:       id,
					TenantID: fmt.Sprintf("tenant-%d", rng.Intn(3)),
					Priority: rng.Intn(4),
					MemBytes: sizes[rng.Intn(len(sizes))],
					RunCost:  uint64(rng.Intn(1000)),
				}
				if _, err := m.Admit(req); err != nil {
					// Rejections (host cap / no preemptible plan) are expected
					// under heavy contention; the job was never registered.
					continue
				}
				completed := false
				deadline := time.Now().Add(20 * time.Second)
				for time.Now().Before(deadline) {
					job, ok := m.GetJob(id)
					if !ok {
						errCh <- fmt.Errorf("worker %d job %s vanished", worker, id)
						break
					}
					if job.State == admit.StateFinished {
						completed = true
						break
					}
					if job.State == admit.StateRunning {
						if rng.Intn(2) == 0 {
							runtime.Gosched()
						}
						// Simulate GPU execution while resident so many jobs
						// overlap and the pool accumulates mixed-order holes.
						time.Sleep(time.Duration(rng.Intn(3)) * time.Millisecond)
						if err := m.Complete(id); err == nil {
							completed = true
							break
						}
					}
					runtime.Gosched()
					time.Sleep(time.Millisecond)
				}
				if !completed {
					errCh <- fmt.Errorf("worker %d job %s did not finish in time", worker, id)
				}
			}
		}(w)
	}
	wg.Wait()
	cancel()
	close(verifyStop)
	verifyWG.Wait()
	close(errCh)

	for err := range errCh {
		t.Error(err)
	}
	if ve, ok := verifyErr.Load().(error); ok && ve != nil {
		t.Fatalf("concurrent invariant violation: %v", ve)
	}

	// Give the reclaimer a final chance, then require a fully drained system.
	for i := 0; i < 200; i++ {
		rep := m.Reclaim()
		if len(rep.Restored) == 0 {
			break
		}
		time.Sleep(2 * time.Millisecond)
	}
	if err := m.Verify(); err != nil {
		t.Fatalf("final stress verify: %v", err)
	}
	st := m.Stats()
	if st.Running != 0 || st.Swapped != 0 {
		t.Fatalf("system not drained: running=%d swapped=%d finished=%d", st.Running, st.Swapped, st.Finished)
	}
	if st.GPUAllocatedBytes != 0 || st.HostUsed != 0 {
		t.Fatalf("resource leak after stress: gpuAllocated=%d hostUsed=%d", st.GPUAllocatedBytes, st.HostUsed)
	}
	if int(st.Finished) != int(st.Admitted) {
		t.Fatalf("admitted=%d but finished=%d", st.Admitted, st.Finished)
	}
	t.Logf("stress stats: admitted=%d victims=%d swapOuts=%d swapIns=%d rejections=%d coalesces=%d",
		st.Admitted, st.PreemptionVictims, st.SwapOuts, st.SwapIns, st.Rejections, st.BuddyCoalesceMerges)
}

func equalStrings(a, b []string) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
