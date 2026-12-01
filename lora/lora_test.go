package lora_test

import (
	"fmt"
	"reflect"
	"strings"
	"testing"

	"prescreen.local/ps-4a36da12ac/lora"
)

// ---- test helpers -------------------------------------------------------

func jointConfig() lora.Config {
	cfg := lora.DefaultConfig()
	cfg.MaxActiveLoRAs = 2
	cfg.MaxHostLoRAs = 4
	cfg.MaxLoRAsPerBatch = 2
	cfg.StepTicks = 3
	cfg.Policy = lora.PolicyJoint
	cfg.Priority = lora.PriorityConfig{
		WaitPerTick:         1,
		SLOWeight:           2,
		CountWeight:         4,
		ResidentBonus:       30,
		StarvationThreshold: 6,
		StarvationBoost:     1_000_000,
	}
	cfg.ValidateEachTick = true
	return cfg
}

// mkSpec builds an adapter with explicit tiered latencies: a cold load pays
// fetchTicks + pcieTicks; a host-cache-warm reload pays only pcieTicks.
func mkSpec(id string, rank int, pcieTicks, fetchTicks int64) lora.AdapterSpec {
	return lora.AdapterSpec{
		ID:                 lora.AdapterID(id),
		Rank:               rank,
		WeightBytes:        int64(rank) * (1 << 20),
		LoadTicksOverride:  lora.Tick(pcieTicks),
		FetchTicksOverride: lora.Tick(fetchTicks),
	}
}

// coldSpec fixes the total cold (storage->VRAM) load duration to total ticks
// with a 1-tick host fetch and the remainder PCIe.
func coldSpec(id string, rank int, total int64) lora.AdapterSpec {
	if total < 2 {
		total = 2
	}
	return mkSpec(id, rank, total-1, 1)
}

func req(id, adapter string, rank int, slo lora.SLO, at, timeout lora.Tick) *lora.Request {
	return lora.NewRequest(id, lora.AdapterID(adapter), rank, slo, at, timeout)
}

func mustRun(t *testing.T, cfg lora.Config, script lora.Script) *lora.Result {
	t.Helper()
	res, err := lora.Run(cfg, script)
	if err != nil {
		t.Fatalf("lora.Run returned error: %v", err)
	}
	if len(res.ValidationErrors) != 0 {
		t.Fatalf("invariant violations during simulation:\n%s", strings.Join(res.ValidationErrors, "\n"))
	}
	return res
}

func byID(t *testing.T, res *lora.Result, id string) *lora.Request {
	t.Helper()
	for _, r := range res.Requests {
		if r.ID == id {
			return r
		}
	}
	t.Fatalf("request %q not found in result", id)
	return nil
}

func slotOf(snap lora.Snapshot, adapter lora.AdapterID) (lora.SlotInfo, bool) {
	for _, s := range snap.VRAM {
		if s.Adapter == adapter {
			return s, true
		}
	}
	return lora.SlotInfo{}, false
}

func maxOccupiedVRAM(snapshots []lora.Snapshot) int {
	m := 0
	for _, snap := range snapshots {
		n := 0
		for _, s := range snap.VRAM {
			if s.Adapter != "" {
				n++
			}
		}
		if n > m {
			m = n
		}
	}
	return m
}

// ---- configuration and validation ---------------------------------------

func TestConfigValidation(t *testing.T) {
	if _, err := lora.New(lora.Config{}); err == nil {
		t.Fatal("zero topology config must be rejected; use lora.DefaultConfig()")
	}
	bad := lora.DefaultConfig()
	bad.MaxActiveLoRAs = 0
	if _, err := lora.New(bad); err == nil {
		t.Fatal("expected error for MaxActiveLoRAs=0")
	}
	bad = lora.DefaultConfig()
	bad.MaxLoRAsPerBatch = bad.MaxActiveLoRAs + 1
	if _, err := lora.New(bad); err == nil {
		t.Fatal("expected error when MaxLoRAsPerBatch > MaxActiveLoRAs")
	}
	bad = lora.DefaultConfig()
	bad.StepTicks = -1
	if _, err := lora.New(bad); err == nil {
		t.Fatal("expected error for negative StepTicks")
	}
}

func TestSubmitValidation(t *testing.T) {
	cfg := jointConfig()
	sched, err := lora.New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if err := sched.RegisterAdapter(mkSpec("A", 16, 1, 1)); err != nil {
		t.Fatal(err)
	}
	if err := sched.Submit(nil); err == nil {
		t.Fatal("nil request must be rejected")
	}
	if err := sched.Submit(req("", "A", 16, lora.SLOStandard, 0, 10)); err == nil {
		t.Fatal("empty request ID must be rejected")
	}
	if err := sched.Submit(req("r1", "NOPE", 16, lora.SLOStandard, 0, 10)); err == nil {
		t.Fatal("unknown adapter must be rejected")
	}
	if err := sched.Submit(req("r2", "A", 8, lora.SLOStandard, 0, 10)); err == nil {
		t.Fatal("rank mismatch must be rejected")
	}
	if err := sched.Submit(req("r3", "A", 16, lora.SLOStandard, 0, 10)); err != nil {
		t.Fatalf("valid request rejected: %v", err)
	}
	if err := sched.Submit(req("r3", "A", 16, lora.SLOStandard, 0, 10)); err == nil {
		t.Fatal("duplicate request ID must be rejected")
	}
}

// ---- state machine and load latency -------------------------------------

func TestStateTransitionsAndLoadLatency(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 2
	cfg.MaxLoRAsPerBatch = 2
	cfg.StepTicks = 2

	// Cold total latency = fetch 1 + PCIe 2 = 3 ticks.
	script := lora.Script{
		Adapters: []lora.AdapterSpec{mkSpec("A", 8, 2, 1)},
		Horizon:  20,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("r1", "A", 8, lora.SLOStandard, 0, 100)},
		},
	}
	res := mustRun(t, cfg, script)

	started := lora.EventsOf(res.Events, lora.EvLoadStarted)
	if len(started) != 1 {
		t.Fatalf("expected 1 load_started, got %d", len(started))
	}
	if ev := started[0]; ev.Tick != 0 || ev.Ticks != 3 || ev.Slot != 0 ||
		ev.From != lora.AdapterUnloaded || ev.To != lora.AdapterLoading {
		t.Fatalf("unexpected load_started event: %+v", ev)
	}
	completed := lora.EventsOf(res.Events, lora.EvLoadCompleted)
	if len(completed) != 1 {
		t.Fatalf("expected 1 load_completed, got %d", len(completed))
	}
	if ev := completed[0]; ev.Tick != 3 || ev.Ticks != 3 ||
		ev.From != lora.AdapterLoading || ev.To != lora.AdapterReady {
		t.Fatalf("unexpected load_completed event: %+v", ev)
	}

	hist := res.Scheduler.Pool().History("A")
	if len(hist) != 2 {
		t.Fatalf("expected 2 transitions, got %+v", hist)
	}
	want := []struct {
		tick lora.Tick
		from lora.AdapterState
		to   lora.AdapterState
	}{
		{0, lora.AdapterUnloaded, lora.AdapterLoading},
		{3, lora.AdapterLoading, lora.AdapterReady},
	}
	for i, w := range want {
		if hist[i].Tick != w.tick || hist[i].From != w.from || hist[i].To != w.to {
			t.Fatalf("transition %d = %+v, want %+v", i, hist[i], w)
		}
	}

	r1 := byID(t, res, "r1")
	if r1.State != lora.RequestCompleted {
		t.Fatalf("r1 state = %s, want Completed", r1.State)
	}
	if r1.AdmitTick != 3 || r1.CompleteTick != 5 {
		t.Fatalf("r1 ticks admit=%d complete=%d, want admit=3 complete=5 (step=2)", r1.AdmitTick, r1.CompleteTick)
	}
	st := res.Stats
	if st.LoadsStarted != 1 || st.LoadsCompleted != 1 || st.Completed != 1 || st.MaxLoadTicks != 3 {
		t.Fatalf("unexpected stats: %+v", st)
	}
	if st.PeakVRAMUsed != 1 {
		t.Fatalf("peak VRAM = %d, want 1", st.PeakVRAMUsed)
	}
}

// ---- reference-count safety: pinned slots are never evicted -------------

func TestRefcountSafetyPinnedSlotDelaysAdmission(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 1
	cfg.MaxHostLoRAs = 4
	cfg.MaxLoRAsPerBatch = 1
	cfg.StepTicks = 10

	sched, err := lora.New(cfg)
	if err != nil {
		t.Fatal(err)
	}
	if err := sched.RegisterAdapter(coldSpec("H", 8, 2)); err != nil { // cold load 2 ticks
		t.Fatal(err)
	}
	if err := sched.RegisterAdapter(coldSpec("C", 8, 2)); err != nil {
		t.Fatal(err)
	}
	if err := sched.Submit(req("h1", "H", 8, lora.SLOStandard, 0, 1000)); err != nil {
		t.Fatal(err)
	}

	preSnap := make(map[lora.Tick]lora.Snapshot)
	postSnap := make(map[lora.Tick]lora.Snapshot)
	for now := lora.Tick(0); now <= 26; now++ {
		if now == 1 {
			if err := sched.Submit(req("c1", "C", 8, lora.SLOStandard, 1, 1000)); err != nil {
				t.Fatal(err)
			}
		}
		preSnap[now] = sched.Snapshot(now)
		sched.OnTick(now)
		postSnap[now] = sched.Snapshot(now)
		if err := sched.ValidateInvariants(); err != nil {
			t.Fatalf("invariant violation at tick %d: %v", now, err)
		}
	}

	events := sched.Events()

	// Core safety property: every eviction decision records refcount 0 and a
	// Ready -> Evicting transition. If the pre-tick snapshot still showed a
	// pin, the batch must have completed and released it in the same tick.
	for _, ev := range lora.EventsOf(events, lora.EvEvictStarted) {
		if ev.RefCount != 0 {
			t.Fatalf("unsafe eviction of %s at tick %d with decision refcount %d",
				ev.Adapter, ev.Tick, ev.RefCount)
		}
		if ev.From != lora.AdapterReady || ev.To != lora.AdapterEvicting {
			t.Fatalf("eviction %s at tick %d has bad transition %s->%s", ev.Adapter, ev.Tick, ev.From, ev.To)
		}
		pre := preSnap[ev.Tick]
		if info, ok := slotOf(pre, ev.Adapter); ok && info.RefCount > 0 {
			releasedSameTick := false
			for _, b := range lora.EventsOf(events, lora.EvBatchCompleted) {
				if b.Tick == ev.Tick && b.BatchID == "batch-1" {
					releasedSameTick = true
				}
			}
			if !releasedSameTick {
				t.Fatalf("eviction of %s at tick %d while pre-tick ref=%d without same-tick release",
					ev.Adapter, ev.Tick, info.RefCount)
			}
		}
	}

	// H is the only slot and its batch runs 10 ticks; C must be blocked with
	// the all-pinned reason before H's batch completes, and H must only be
	// evicted after that completion.
	blocks := lora.EventsOf(events, lora.EvLoadBlocked)
	if len(blocks) == 0 {
		t.Fatal("expected load_blocked events while the sole slot was pinned")
	}
	for _, b := range blocks {
		if b.Adapter != "C" || b.Reason != lora.ReasonAllVRAMSlicesPinned {
			t.Fatalf("unexpected blocked event: %+v", b)
		}
	}

	var hBatchCompleteTick, hEvictTick lora.Tick = -1, -1
	for _, ev := range events {
		if ev.Type == lora.EvBatchCompleted {
			// batch-1 is H's first batch (h1)
			if ev.BatchID == "batch-1" {
				hBatchCompleteTick = ev.Tick
			}
		}
		if ev.Type == lora.EvEvictStarted && ev.Adapter == "H" {
			hEvictTick = ev.Tick
		}
	}
	if hBatchCompleteTick < 0 {
		t.Fatal("H batch completion event missing")
	}
	if hEvictTick < 0 {
		t.Fatal("H eviction event missing (C should eventually recycle H)")
	}
	if hEvictTick < hBatchCompleteTick {
		t.Fatalf("H evicted at %d before its batch completed at %d", hEvictTick, hBatchCompleteTick)
	}

	// While H's batch is in flight its slot must carry a positive refcount
	// and stay Ready (never Loading/Evicting).
	hBatchStart := lora.Tick(-1)
	for _, ev := range events {
		if ev.Type == lora.EvBatchPlanned && ev.BatchID == "batch-1" {
			hBatchStart = ev.Tick
		}
	}
	if hBatchStart < 0 {
		t.Fatal("H batch never planned")
	}
	for tick := hBatchStart + 1; tick < hBatchCompleteTick; tick++ {
		info, ok := slotOf(postSnap[tick], "H")
		if !ok {
			t.Fatalf("tick %d: H not resident while its batch is in flight", tick)
		}
		if info.State != lora.AdapterReady || info.RefCount <= 0 {
			t.Fatalf("tick %d: H unsafe state=%s ref=%d during in-flight batch", tick, info.State, info.RefCount)
		}
	}
	for tick := hBatchCompleteTick; tick <= hEvictTick; tick++ {
		info, ok := slotOf(postSnap[tick], "H")
		if ok && info.RefCount != 0 {
			t.Fatalf("tick %d: H refcount=%d after batch completion before eviction", tick, info.RefCount)
		}
	}
	if rc := sched.Pool().RefCount("H"); rc != 0 {
		t.Fatalf("H final refcount = %d, want 0 after drain", rc)
	}

	h1 := findRequestInSched(t, sched, "h1")
	c1 := findRequestInSched(t, sched, "c1")
	if h1.State != lora.RequestCompleted || c1.State != lora.RequestCompleted {
		t.Fatalf("final states h1=%s c1=%s", h1.State, c1.State)
	}
	if st := sched.Stats(); st.PeakVRAMUsed != 1 {
		t.Fatalf("peak VRAM = %d, hard cap is 1", st.PeakVRAMUsed)
	}

	hist := sched.Pool().History("H")
	sawEvicting := false
	for _, tr := range hist {
		if tr.To == lora.AdapterEvicting {
			sawEvicting = true
		}
	}
	if !sawEvicting {
		t.Fatalf("H transition history never entered Evicting: %+v", hist)
	}
}

func findRequestInSched(t *testing.T, sched *lora.Scheduler, id string) *lora.Request {
	t.Helper()
	for _, r := range sched.RequestList() {
		if r.ID == id {
			return r
		}
	}
	t.Fatalf("request %s missing", id)
	return nil
}

// ---- aggregation across overlapping in-flight batches + LRU order -------

func TestRefcountAggregationAndLRUVictim(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 2
	cfg.MaxHostLoRAs = 4
	cfg.MaxLoRAsPerBatch = 1
	cfg.StepTicks = 5

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			coldSpec("A", 8, 2), // cold total 2 -> Ready at t2
			coldSpec("B", 8, 3), // cold total 3 -> Ready at t3
			coldSpec("C", 8, 2),
		},
		Horizon: 40,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("a1", "A", 8, lora.SLOStandard, 0, 1000)},
			{At: 0, Request: req("a2", "A", 8, lora.SLOStandard, 0, 1000)},
			{At: 0, Request: req("b1", "B", 8, lora.SLOStandard, 0, 1000)},
			{At: 3, Request: req("a3", "A", 8, lora.SLOStandard, 3, 1000)},
			{At: 4, Request: req("c1", "C", 8, lora.SLOStandard, 4, 1000)},
		},
	}
	res := mustRun(t, cfg, script)

	for _, id := range []string{"a1", "a2", "a3", "b1", "c1"} {
		if r := byID(t, res, id); r.State != lora.RequestCompleted {
			t.Fatalf("%s state = %s", id, r.State)
		}
	}
	if res.Stats.PeakVRAMUsed > 2 {
		t.Fatalf("peak VRAM %d exceeds cap 2", res.Stats.PeakVRAMUsed)
	}
	if got := maxOccupiedVRAM(res.Snapshots); got > 2 {
		t.Fatalf("snapshot scan saw %d occupied VRAM slots", got)
	}

	// Exactly one eviction: B is the LRU idle victim once its batch drains;
	// A stays pinned by overlapping batches longer.
	evictStarts := lora.EventsOf(res.Events, lora.EvEvictStarted)
	if len(evictStarts) != 1 {
		t.Fatalf("expected exactly 1 eviction, got %d: %+v", len(evictStarts), evictStarts)
	}
	if evictStarts[0].Adapter != "B" {
		t.Fatalf("expected LRU victim B, got %s at tick %d", evictStarts[0].Adapter, evictStarts[0].Tick)
	}
	if evictStarts[0].Tick != 8 {
		t.Fatalf("expected B eviction at tick 8 (batch-2 drains at 8), got %d", evictStarts[0].Tick)
	}
	if evictStarts[0].RefCount != 0 {
		t.Fatalf("B evicted with decision refcount %d, want 0", evictStarts[0].RefCount)
	}

	// The recycled slot must immediately host C in Loading state.
	evTick := int(evictStarts[0].Tick)
	postEv := res.Snapshots[evTick]
	cInfo, ok := slotOf(postEv, "C")
	if !ok || cInfo.State != lora.AdapterLoading {
		t.Fatalf("post-eviction snapshot tick %d: C info=%+v ok=%v, want C Loading", evTick, cInfo, ok)
	}

	// A aggregated three requests across two overlapping batches: its peak
	// refcount must reach 3 (2 from batch-1 + 1 from batch-3).
	peakA := 0
	for _, snap := range res.Snapshots {
		if info, ok := slotOf(snap, "A"); ok && info.RefCount > peakA {
			peakA = info.RefCount
		}
	}
	if peakA != 3 {
		t.Fatalf("A peak refcount = %d, want 3 (aggregation across in-flight batches)", peakA)
	}
	if res.Stats.ByAdapter["B"].Evictions != 1 || res.Stats.ByAdapter["A"].Evictions != 0 {
		t.Fatalf("unexpected per-adapter eviction stats: A=%d B=%d",
			res.Stats.ByAdapter["A"].Evictions, res.Stats.ByAdapter["B"].Evictions)
	}
}

// ---- anti-starvation: joint aging/SLO boost vs naive resident-first ------

// fairnessScript builds a sustained high-count hot stream plus two cold
// long-tail adapters. tightDeadline>0 gives the cold requests a short
// relative deadline so the naive policy can time them out.
func fairnessScript(tightDeadline lora.Tick, horizon lora.Tick) lora.Script {
	ads := []lora.AdapterSpec{
		coldSpec("HOT", 16, 2), // cold total 2
		coldSpec("C1", 8, 3),   // cold total 3 (pcie2 fetch1)
		coldSpec("C2", 8, 3),
	}
	var arrivals []lora.Arrival
	for tick := lora.Tick(0); tick <= 60; tick++ {
		for k := 0; k < 5; k++ {
			id := fmt.Sprintf("hot-%d-%d", tick, k)
			arrivals = append(arrivals, lora.Arrival{
				At:      tick,
				Request: req(id, "HOT", 16, lora.SLOStandard, tick, 1000),
			})
		}
	}
	c1Timeout := lora.Tick(1000)
	c2Timeout := lora.Tick(1000)
	if tightDeadline > 0 {
		c1Timeout = tightDeadline
		c2Timeout = tightDeadline
	}
	arrivals = append(arrivals,
		lora.Arrival{At: 1, Request: req("c1", "C1", 8, lora.SLOBestEffort, 1, c1Timeout)},
		lora.Arrival{At: 2, Request: req("c2", "C2", 8, lora.SLOCritical, 2, c2Timeout)},
	)
	return lora.Script{Adapters: ads, Arrivals: arrivals, Horizon: horizon}
}

func naiveConfig() lora.Config {
	cfg := jointConfig()
	cfg.Policy = lora.PolicyResidentFirst
	return cfg
}

func TestAntiStarvationJointBeatsNaive(t *testing.T) {
	jointCfg := jointConfig()
	jointCfg.MaxLoRAsPerBatch = 1
	naiveCfg := naiveConfig()
	naiveCfg.MaxLoRAsPerBatch = 1

	// Long deadlines: both policies eventually finish; compare admission
	// latency of the cold adapters under the same sustained hot load.
	joint := mustRun(t, jointCfg, fairnessScript(0, 130))
	naive := mustRun(t, naiveCfg, fairnessScript(0, 130))

	jc1 := byID(t, joint, "c1")
	jc2 := byID(t, joint, "c2")
	nc1 := byID(t, naive, "c1")
	nc2 := byID(t, naive, "c2")

	t.Logf("joint  c1 admit=%d complete=%d (wait=%d); c2 admit=%d complete=%d (wait=%d)",
		jc1.AdmitTick, jc1.CompleteTick, jc1.AdmitTick-jc1.Arrival,
		jc2.AdmitTick, jc2.CompleteTick, jc2.AdmitTick-jc2.Arrival)
	t.Logf("naive  c1 admit=%d complete=%d (wait=%d); c2 admit=%d complete=%d (wait=%d)",
		nc1.AdmitTick, nc1.CompleteTick, nc1.AdmitTick-nc1.Arrival,
		nc2.AdmitTick, nc2.CompleteTick, nc2.AdmitTick-nc2.Arrival)

	// Exact deterministic schedule locked from the policy trace: the joint
	// aging/starvation boost admits C1 at tick 7 (age 6 hits the threshold)
	// and C2 at tick 13 once its slot chain frees; the count-first naive
	// policy keeps selecting the 5-request hot group every tick until the
	// hot stream ends at tick 60, admitting C1 only at tick 61.
	if jc1.AdmitTick != 7 || jc1.CompleteTick != 10 {
		t.Fatalf("joint C1 ticks admit=%d complete=%d, want 7/10", jc1.AdmitTick, jc1.CompleteTick)
	}
	if jc2.AdmitTick != 13 || jc2.CompleteTick != 16 {
		t.Fatalf("joint C2 ticks admit=%d complete=%d, want 13/16", jc2.AdmitTick, jc2.CompleteTick)
	}
	if nc1.AdmitTick != 61 || nc1.CompleteTick != 64 {
		t.Fatalf("naive C1 ticks admit=%d complete=%d, want 61/64", nc1.AdmitTick, nc1.CompleteTick)
	}
	if nc2.AdmitTick != 66 || nc2.CompleteTick != 69 {
		t.Fatalf("naive C2 ticks admit=%d complete=%d, want 66/69", nc2.AdmitTick, nc2.CompleteTick)
	}

	if joint.Stats.TimedOut != 0 || naive.Stats.TimedOut != 0 {
		t.Fatalf("far-deadline runs should have no timeouts: joint=%d naive=%d",
			joint.Stats.TimedOut, naive.Stats.TimedOut)
	}

	// Tight deadlines: the joint policy meets both cold SLO deadlines while
	// the naive policy starves them past their deadlines.
	jointTight := mustRun(t, jointCfg, fairnessScript(25, 130))
	naiveTight := mustRun(t, naiveCfg, fairnessScript(25, 130))

	if jointTight.Stats.TimedOut != 0 {
		t.Fatalf("joint tight run had %d timeouts; events:\n%s",
			jointTight.Stats.TimedOut, traceSummary(jointTight.Events))
	}
	jtc1 := byID(t, jointTight, "c1")
	jtc2 := byID(t, jointTight, "c2")
	if !completedBy(jtc1, 26) || !completedBy(jtc2, 27) {
		t.Fatalf("joint cold requests missed deadlines: c1 complete=%d deadline=26; c2 complete=%d deadline=27",
			jtc1.CompleteTick, jtc2.CompleteTick)
	}
	if naiveTight.Stats.TimedOut < 2 {
		t.Fatalf("naive tight run expected >=2 cold timeouts, got %d", naiveTight.Stats.TimedOut)
	}
	ntc1 := byID(t, naiveTight, "c1")
	ntc2 := byID(t, naiveTight, "c2")
	if ntc1.State != lora.RequestTimedOut || ntc2.State != lora.RequestTimedOut {
		t.Fatalf("naive cold states c1=%s c2=%s, want TimedOut", ntc1.State, ntc2.State)
	}
}

func completedBy(r *lora.Request, deadline lora.Tick) bool {
	return r.State == lora.RequestCompleted && r.CompleteTick <= deadline
}

func traceSummary(events []lora.Event) string {
	var b strings.Builder
	for _, ev := range events {
		if ev.Type == lora.EvLoadBlocked || ev.Type == lora.EvRequestTimeout ||
			ev.Type == lora.EvEvictStarted || ev.Type == lora.EvLoadStarted ||
			ev.Type == lora.EvLoadCompleted || ev.Type == lora.EvBatchPlanned {
			fmt.Fprintf(&b, "t=%d %s adapter=%s req=%s batch=%s ticks=%d reason=%s %s\n",
				ev.Tick, ev.Type, ev.Adapter, ev.RequestID, ev.BatchID, ev.Ticks, ev.Reason, ev.Detail)
		}
	}
	return b.String()
}

// ---- deadline handling --------------------------------------------------

func TestDeadlineTimeoutAndLateCompletion(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 1
	cfg.MaxLoRAsPerBatch = 1
	cfg.StepTicks = 2

	// Long cold load (total 10): r-fast expires at tick 3 while queued.
	script := lora.Script{
		Adapters: []lora.AdapterSpec{mkSpec("A", 8, 9, 1)}, // cold total 10
		Horizon:  25,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("rf", "A", 8, lora.SLOStandard, 0, 3)},
			{At: 0, Request: req("rs", "A", 8, lora.SLOStandard, 0, 100)},
		},
	}
	res := mustRun(t, cfg, script)
	rf := byID(t, res, "rf")
	rs := byID(t, res, "rs")
	if rf.State != lora.RequestTimedOut {
		t.Fatalf("rf state=%s want TimedOut", rf.State)
	}
	to := lora.EventsOf(res.Events, lora.EvRequestTimeout)
	if len(to) != 1 || to[0].Tick != 3 || to[0].RequestID != "rf" {
		t.Fatalf("unexpected timeout events: %+v", to)
	}
	if rs.State != lora.RequestCompleted {
		t.Fatalf("rs state=%s want Completed", rs.State)
	}
	if res.Stats.TimedOut != 1 {
		t.Fatalf("Stats.TimedOut=%d want 1", res.Stats.TimedOut)
	}

	// A request whose batch runs past its deadline completes late but is not
	// killed (compute correctness over SLO marking).
	cfg2 := jointConfig()
	cfg2.MaxActiveLoRAs = 1
	cfg2.MaxLoRAsPerBatch = 1
	cfg2.StepTicks = 10
	script2 := lora.Script{
		Adapters: []lora.AdapterSpec{coldSpec("B", 8, 2)}, // ready at t=2, batch end 12
		Horizon:  20,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("late", "B", 8, lora.SLOStandard, 0, 5)}, // deadline 5
		},
	}
	res2 := mustRun(t, cfg2, script2)
	late := byID(t, res2, "late")
	if late.State != lora.RequestCompleted || !late.Late {
		t.Fatalf("late request state=%s late=%v, want Completed+Late", late.State, late.Late)
	}
	if late.CompleteTick != 12 {
		t.Fatalf("late complete tick=%d want 12", late.CompleteTick)
	}
	if res2.Stats.LateCompleted != 1 {
		t.Fatalf("LateCompleted=%d want 1", res2.Stats.LateCompleted)
	}
}

// ---- peak slot hard cap under a large deterministic workload ------------

func TestSlotHardCapAndFairDrainUnderStress(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 3
	cfg.MaxHostLoRAs = 5
	cfg.MaxLoRAsPerBatch = 2
	cfg.StepTicks = 2

	var ads []lora.AdapterSpec
	var arrivals []lora.Arrival
	for i := 0; i < 12; i++ {
		id := fmt.Sprintf("A%02d", i)
		rank := 8 + i%4
		ads = append(ads, coldSpec(id, rank, int64(2+i%5))) // cold total 2..6
		base := lora.Tick(i * 7)
		for k := 0; k < 1+(i%3); k++ {
			at := base + lora.Tick(k*2)
			rid := fmt.Sprintf("r-%s-%d", id, k)
			arrivals = append(arrivals, lora.Arrival{
				At:      at,
				Request: req(rid, id, rank, lora.SLO(1+i%3), at, 10000),
			})
		}
	}
	ads = append(ads, coldSpec("HOT", 16, 2))
	for tick := lora.Tick(0); tick < 120; tick += 3 {
		for k := 0; k < 4; k++ {
			id := fmt.Sprintf("hot-%d-%d", tick, k)
			arrivals = append(arrivals, lora.Arrival{
				At:      tick,
				Request: req(id, "HOT", 16, lora.SLOStandard, tick, 10000),
			})
		}
	}

	res := mustRun(t, cfg, lora.Script{Adapters: ads, Arrivals: arrivals, Horizon: 400})

	if got := maxOccupiedVRAM(res.Snapshots); got > cfg.MaxActiveLoRAs {
		t.Fatalf("peak occupied VRAM per snapshots = %d > cap %d", got, cfg.MaxActiveLoRAs)
	}
	if res.Stats.PeakVRAMUsed > cfg.MaxActiveLoRAs {
		t.Fatalf("Stats peak VRAM %d > cap %d", res.Stats.PeakVRAMUsed, cfg.MaxActiveLoRAs)
	}
	for _, snap := range res.Snapshots {
		hostUsed := 0
		for _, h := range snap.Host {
			if h.Adapter != "" {
				hostUsed++
			}
		}
		if hostUsed > cfg.MaxHostLoRAs {
			t.Fatalf("tick %d host slots used %d > cap %d", snap.Tick, hostUsed, cfg.MaxHostLoRAs)
		}
	}
	if res.Stats.PeakHostUsed > cfg.MaxHostLoRAs {
		t.Fatalf("peak host %d > cap %d", res.Stats.PeakHostUsed, cfg.MaxHostLoRAs)
	}
	if res.Stats.MaxBatchKinds > cfg.MaxLoRAsPerBatch {
		t.Fatalf("max batch kinds %d > cap %d", res.Stats.MaxBatchKinds, cfg.MaxLoRAsPerBatch)
	}
	if res.Stats.Evictions == 0 {
		t.Fatal("expected LRU evictions with 13 adapters and 3 VRAM slots")
	}
	for _, r := range res.Requests {
		if r.State != lora.RequestCompleted {
			t.Fatalf("request %s adapter %s ended in state %s", r.ID, r.Adapter, r.State)
		}
	}
	if res.Stats.TimedOut != 0 {
		t.Fatalf("stress run had %d timeouts", res.Stats.TimedOut)
	}
	if res.Stats.MaxAdmitWait > 80 {
		t.Fatalf("max admission wait %d ticks exceeds fairness bound 80", res.Stats.MaxAdmitWait)
	}
	t.Logf("stress stats: %+v", res.Stats)
}

// ---- CPU host cache tiering ---------------------------------------------

func TestHostCacheWarmReloadIsFaster(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 1
	cfg.MaxHostLoRAs = 3
	cfg.MaxLoRAsPerBatch = 1
	cfg.StepTicks = 2

	// A: PCIe 1 tick, fetch 1 tick -> cold total 2, warm reload 1.
	// B: same profile.
	script := lora.Script{
		Adapters: []lora.AdapterSpec{mkSpec("A", 8, 1, 1), mkSpec("B", 8, 1, 1)},
		Horizon:  20,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("a1", "A", 8, lora.SLOStandard, 0, 1000)},
			{At: 4, Request: req("b1", "B", 8, lora.SLOStandard, 4, 1000)},
			{At: 8, Request: req("a2", "A", 8, lora.SLOStandard, 8, 1000)},
		},
	}
	res := mustRun(t, cfg, script)

	starts := lora.EventsOf(res.Events, lora.EvLoadStarted)
	if len(starts) != 3 {
		t.Fatalf("expected 3 load starts (A cold, B cold, A warm), got %d: %+v", len(starts), starts)
	}
	if starts[0].Adapter != "A" || starts[0].Ticks != 2 {
		t.Fatalf("first A load should be cold total 2: %+v", starts[0])
	}
	if starts[1].Adapter != "B" || starts[1].Ticks != 2 {
		t.Fatalf("B load should be cold total 2: %+v", starts[1])
	}
	if starts[2].Adapter != "A" || starts[2].Ticks != 1 {
		t.Fatalf("second A load should be host-warm PCIe-only 1: %+v", starts[2])
	}
	if got := lora.CountEvents(res.Events, lora.EvHostCacheEvicted); got != 0 {
		t.Fatalf("host cache (cap 3) should not evict in this scenario, got %d", got)
	}
	for _, id := range []string{"a1", "b1", "a2"} {
		if r := byID(t, res, id); r.State != lora.RequestCompleted {
			t.Fatalf("%s state=%s", id, r.State)
		}
	}
}

func TestHostCacheLRUEviction(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 2
	cfg.MaxHostLoRAs = 2
	cfg.MaxLoRAsPerBatch = 2
	cfg.StepTicks = 1

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			mkSpec("A", 8, 1, 1),
			mkSpec("B", 8, 1, 1),
			mkSpec("C", 8, 1, 1),
		},
		Horizon: 12,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("a", "A", 8, lora.SLOStandard, 0, 100)},
			{At: 0, Request: req("b", "B", 8, lora.SLOStandard, 0, 100)},
			{At: 0, Request: req("c", "C", 8, lora.SLOStandard, 0, 100)},
		},
	}
	res := mustRun(t, cfg, script)
	hostEvicts := lora.EventsOf(res.Events, lora.EvHostCacheEvicted)
	if len(hostEvicts) != 1 {
		t.Fatalf("expected 1 host LRU eviction, got %d: %+v", len(hostEvicts), hostEvicts)
	}
	if hostEvicts[0].Adapter != "A" {
		t.Fatalf("host LRU should evict A (tie broken by slot order), got %s", hostEvicts[0].Adapter)
	}
	if res.Stats.PeakHostUsed > 2 {
		t.Fatalf("peak host %d exceeds cap 2", res.Stats.PeakHostUsed)
	}
}

// TestHostCachePinBlocksAdmission exercises the CPU host-cache pin path:
// with one host slot and a long first transfer, concurrent cold adapters must
// be delayed with the host-pinned reason rather than corrupting the transfer.
func TestHostCachePinBlocksAdmission(t *testing.T) {
	cfg := jointConfig()
	cfg.MaxActiveLoRAs = 3
	cfg.MaxHostLoRAs = 1
	cfg.MaxLoRAsPerBatch = 3
	cfg.StepTicks = 1

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			mkSpec("A", 8, 5, 1), // cold total 6
			mkSpec("B", 8, 5, 1),
			mkSpec("C", 8, 5, 1),
		},
		Horizon: 40,
		Arrivals: []lora.Arrival{
			{At: 0, Request: req("a", "A", 8, lora.SLOStandard, 0, 1000)},
			{At: 0, Request: req("b", "B", 8, lora.SLOStandard, 0, 1000)},
			{At: 0, Request: req("c", "C", 8, lora.SLOStandard, 0, 1000)},
		},
	}
	res := mustRun(t, cfg, script)

	hostBlocks := 0
	for _, ev := range lora.EventsOf(res.Events, lora.EvLoadBlocked) {
		if ev.Reason == lora.ReasonHostCachePinned {
			hostBlocks++
		}
	}
	if hostBlocks == 0 {
		t.Fatal("expected host-cache-pinned blocking events with MaxHostLoRAs=1")
	}
	if res.Stats.PeakHostUsed > 1 {
		t.Fatalf("peak host usage %d exceeds hard cap 1", res.Stats.PeakHostUsed)
	}
	for _, id := range []string{"a", "b", "c"} {
		if r := byID(t, res, id); r.State != lora.RequestCompleted {
			t.Fatalf("request %s ended in state %s", id, r.State)
		}
	}
}

// ---- determinism --------------------------------------------------------

func TestDeterministicTrace(t *testing.T) {
	cfg := jointConfig()
	script := fairnessScript(0, 130)
	r1 := mustRun(t, cfg, script)
	r2 := mustRun(t, cfg, script)
	if !reflect.DeepEqual(r1.Events, r2.Events) {
		t.Fatal("event traces differ between identical runs")
	}
	if !reflect.DeepEqual(r1.Snapshots, r2.Snapshots) {
		t.Fatal("snapshots differ between identical runs")
	}
	if !reflect.DeepEqual(r1.Requests, r2.Requests) {
		t.Fatal("request outcomes differ between identical runs")
	}
}
