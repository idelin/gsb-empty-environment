package alua_test

import (
	"context"
	"errors"
	"fmt"
	"testing"
	"time"

	"prescreen.local/ps-706b897d05/alua"
)

type submitOutcome struct {
	id   uint64
	err  error
	path string
	tier alua.RouteTier
}

func newTestManager(t *testing.T, cfg alua.Config, fake *FakeArray) *alua.Manager {
	t.Helper()
	m := alua.New(cfg, fake)
	t.Cleanup(func() { _ = m.Close() })
	return m
}

// TestOverlappingWritesOrderedDuringFailover is the headline reliability test:
// two writes to the same LBA are in flight/queued when the first path fails
// with either a retryable transport reset or an ALUA State Changed Check
// Condition. The manager must issue an explicit STPG to the standby peer,
// replay the unacknowledged write first, and only then release the queued
// overlapping write — so the final value is always the last submission.
func TestOverlappingWritesOrderedDuringFailover(t *testing.T) {
	cases := []struct {
		name   string
		fault  string
		hookFn func(pathID string, call int, req *alua.Request) error
	}{
		{
			name:  "transport-reset",
			fault: "transport",
			hookFn: func(pathID string, call int, _ *alua.Request) error {
				if pathID == "a" && call == 1 {
					return alua.NewTransportError("a", "write", errors.New("connection reset by peer"))
				}
				return nil
			},
		},
		{
			name:  "alua-state-changed",
			fault: "sense",
			hookFn: func(pathID string, call int, _ *alua.Request) error {
				if pathID == "a" && call == 1 {
					return alua.NewALUAStateChangedSense("a")
				}
				return nil
			},
		},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			fake := newFakeArray()
			fake.TransitionDelay = 40 * time.Millisecond
			fake.addPath("a", 0, alua.StateOptimized, true)
			fake.addPath("b", 1, alua.StateStandby, true)
			fake.DispatchError = tc.hookFn
			hold := fake.setHold("a", 1)

			m := newTestManager(t, alua.Config{
				SwitchTimeout:    2 * time.Second,
				STPGPollInterval: 2 * time.Millisecond,
				MaxAttempts:      8,
				Damp:             alua.DampConfig{FailThreshold: 10, RecoverThreshold: 1},
			}, fake)
			addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
			addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateStandby})

			outCh := make(chan submitOutcome, 2)
			go func() {
				res, err := m.Submit(context.Background(), writeRequest(1, 0, "A"))
				o := submitOutcome{id: 1, err: err}
				if res != nil {
					o.path = res.PathID
				}
				outCh <- o
			}()
			waitFor(t, time.Second, func() bool { return m.Stats().Submitted >= 1 }, "W1 enqueued")
			go func() {
				res, err := m.Submit(context.Background(), writeRequest(2, 0, "B"))
				o := submitOutcome{id: 2, err: err}
				if res != nil {
					o.path = res.PathID
				}
				outCh <- o
			}()
			waitFor(t, time.Second, func() bool { return m.Stats().Submitted >= 2 }, "W2 enqueued")

			select {
			case got := <-fake.Started:
				if got != "a" {
					t.Fatalf("first backend dispatch on path %q, want a", got)
				}
			case <-time.After(2 * time.Second):
				t.Fatal("W1 never reached the backend")
			}
			waitFor(t, 2*time.Second, func() bool {
				s := m.Stats()
				return s.ActiveDepth == 1 && s.QueueDepth == 1
			}, "W1 in flight and W2 queued behind the overlap barrier")

			// Release the in-flight write: the first attempt now fails and the
			// failover/STPG/replay machinery takes over.
			close(hold)

			byID := make(map[uint64]submitOutcome, 2)
			for i := 0; i < 2; i++ {
				select {
				case o := <-outCh:
					byID[o.id] = o
				case <-time.After(10 * time.Second):
					t.Fatalf("timed out waiting for submit result %d", i+1)
				}
			}

			if completed := drainCompletedOrder(m); fmt.Sprintf("%v", completed) != "[1 2]" {
				t.Fatalf("manager completion/ack order %v, want [1 2]", completed)
			}
			for id, o := range byID {
				if o.err != nil {
					t.Fatalf("request %d failed: %v", id, o.err)
				}
			}
			if byID[1].path != "b" || byID[2].path != "b" {
				t.Fatalf("replayed writes used paths W1=%q W2=%q, want b/b after STPG failover",
					byID[1].path, byID[2].path)
			}

			if got := fake.storeValue(0); got != "B" {
				t.Fatalf("final LBA 0 value = %q, want %q: out-of-order overwrite during switch", got, "B")
			}

			log := fake.snapshotDispatches()
			lastOrder := map[uint64]int{}
			firstOrder := map[uint64]int{}
			attempts := map[uint64]int{}
			firstBDispatch := 0
			for _, d := range log {
				attempts[d.ReqID]++
				if firstOrder[d.ReqID] == 0 || d.Order < firstOrder[d.ReqID] {
					firstOrder[d.ReqID] = d.Order
				}
				if d.Order > lastOrder[d.ReqID] {
					lastOrder[d.ReqID] = d.Order
				}
				if d.PathID == "b" && (firstBDispatch == 0 || d.Order < firstBDispatch) {
					firstBDispatch = d.Order
				}
			}
			if attempts[1] < 2 {
				t.Fatalf("W1 attempts = %d, want original attempt + replay", attempts[1])
			}
			if !(lastOrder[1] < firstOrder[2]) {
				t.Fatalf("order violation: W1 last replay order %d is not before W2 first dispatch %d; log=%+v",
					lastOrder[1], firstOrder[2], log)
			}

			stpgs := fake.snapshotSTPGs()
			if len(stpgs) == 0 {
				t.Fatal("expected an explicit STPG switch, got none")
			}
			if stpgs[0].PGID != 1 || stpgs[0].Want != alua.StateOptimized {
				t.Fatalf("STPG target = pg %d state %s, want pg1 Active/Optimized", stpgs[0].PGID, stpgs[0].Want)
			}
			if firstBDispatch == 0 || firstBDispatch < stpgs[0].Order {
				t.Fatalf("Standby peer path b received I/O at order %d before STPG at order %d",
					firstBDispatch, stpgs[0].Order)
			}

			stats := m.Stats()
			if stats.FailoverCycles != 1 {
				t.Fatalf("FailoverCycles = %d, want exactly 1 coalesced cycle", stats.FailoverCycles)
			}
			if stats.STPGCalls < 1 {
				t.Fatalf("STPGCalls = %d, want >= 1", stats.STPGCalls)
			}
		})
	}
}

// TestThreeOverlappingWritesStrictOrder extends the ordering proof to three
// back-to-back overlapping writes with a fast first-attempt failure and a
// real STPG transition delay.
func TestThreeOverlappingWritesStrictOrder(t *testing.T) {
	fake := newFakeArray()
	fake.TransitionDelay = 30 * time.Millisecond
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.addPath("b", 1, alua.StateStandby, true)
	fake.DispatchError = func(pathID string, call int, _ *alua.Request) error {
		if pathID == "a" && call == 1 {
			return alua.NewTransportError("a", "write", errors.New("link flap reset"))
		}
		return nil
	}
	m := newTestManager(t, alua.Config{
		SwitchTimeout:    2 * time.Second,
		STPGPollInterval: 2 * time.Millisecond,
		MaxAttempts:      8,
		Damp:             alua.DampConfig{FailThreshold: 10},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
	addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateStandby})

	outCh := make(chan submitOutcome, 3)
	for _, spec := range []struct {
		id      uint64
		payload string
	}{{1, "A"}, {2, "B"}, {3, "C"}} {
		spec := spec
		go func() {
			res, err := m.Submit(context.Background(), writeRequest(spec.id, 0, spec.payload))
			o := submitOutcome{id: spec.id, err: err}
			if res != nil {
				o.path = res.PathID
			}
			outCh <- o
		}()
		want := spec.id
		waitFor(t, time.Second, func() bool { return m.Stats().Submitted >= int64(want) }, "enqueue "+spec.payload)
	}

	byID := map[uint64]submitOutcome{}
	for i := 0; i < 3; i++ {
		select {
		case o := <-outCh:
			byID[o.id] = o
		case <-time.After(10 * time.Second):
			t.Fatalf("timeout waiting for write %d", i+1)
		}
	}
	if completed := drainCompletedOrder(m); fmt.Sprintf("%v", completed) != "[1 2 3]" {
		t.Fatalf("manager ack order %v, want [1 2 3]", completed)
	}
	for id, o := range byID {
		if o.err != nil {
			t.Fatalf("write %d error: %v", id, o.err)
		}
	}
	if got := fake.storeValue(0); got != "C" {
		t.Fatalf("final value %q want C", got)
	}

	log := fake.snapshotDispatches()
	first := map[uint64]int{}
	last := map[uint64]int{}
	for _, d := range log {
		if first[d.ReqID] == 0 || d.Order < first[d.ReqID] {
			first[d.ReqID] = d.Order
		}
		if d.Order > last[d.ReqID] {
			last[d.ReqID] = d.Order
		}
	}
	if !(last[1] < first[2] && last[2] < first[3]) {
		t.Fatalf("dispatch/replay order violated: first=%v last=%v", first, last)
	}
}

// TestPathFlapDampingSuppressesOscillation drives a scripted probe sequence
// against a manual clock: isolated blips never declare the path down,
// sustained failures toggle with hysteresis, and repeated flaps enter
// quarantine. Probe damping alone must never trigger STPG/failover cycles.
func TestPathFlapDampingSuppressesOscillation(t *testing.T) {
	clk := newManualClock()
	fake := newFakeArray()
	m := newTestManager(t, alua.Config{
		Clock:         clk,
		SwitchTimeout: time.Second,
		Damp: alua.DampConfig{
			FailThreshold:    3,
			RecoverThreshold: 2,
			FlapWindow:       30 * time.Second,
			FlapLimit:        3,
			Quarantine:       10 * time.Second,
		},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
	addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 0, State: alua.StateOptimized})

	observe := func(ok bool, advance time.Duration) {
		clk.advance(advance)
		var probeErr error
		if !ok {
			probeErr = errors.New("probe timeout")
		}
		if err := m.ReportProbeResult("a", probeErr); err != nil {
			t.Fatalf("ReportProbeResult: %v", err)
		}
	}
	linkUp := func() bool {
		p, ok := m.GetPath("a")
		if !ok {
			t.Fatal("path a missing")
		}
		return p.LinkUp
	}
	selected := func() string { return m.Select().PathID }

	observe(true, 0)
	if !linkUp() {
		t.Fatal("path should start healthy")
	}

	// One isolated probe failure is suppressed by the failure threshold.
	observe(false, time.Second)
	if !linkUp() {
		t.Fatal("single transient probe failure must not damp the path down")
	}
	observe(true, time.Second)
	if !linkUp() || selected() != "a" {
		t.Fatalf("blip should be invisible to routing: linkUp=%v selected=%q", linkUp(), selected())
	}

	// Three consecutive failures declare the first down-edge.
	observe(false, time.Second)
	observe(false, time.Second)
	observe(false, time.Second)
	if linkUp() {
		t.Fatal("three consecutive failures must declare path down")
	}
	if d := m.Select(); d.PathID != "b" || d.Tier != alua.TierOptimized {
		t.Fatalf("while a is damped, want b on Optimized tier, got %+v", d)
	}

	// Recovery uses the success hysteresis threshold.
	observe(true, time.Second)
	if linkUp() {
		t.Fatal("one success must not recover with RecoverThreshold=2")
	}
	observe(true, time.Second)
	if !linkUp() || selected() != "a" {
		t.Fatalf("recovery streak should restore preferred a: linkUp=%v selected=%q", linkUp(), selected())
	}

	// Second sustained flap cycle.
	observe(false, time.Second)
	observe(false, time.Second)
	observe(false, time.Second)
	if linkUp() {
		t.Fatal("second sustained failure episode should declare down")
	}
	observe(true, time.Second)
	observe(true, time.Second)
	if !linkUp() {
		t.Fatal("second episode should recover after hysteresis streak")
	}

	// Third down-edge inside the sliding window opens quarantine.
	observe(false, time.Second)
	observe(false, time.Second)
	observe(false, time.Second)
	if linkUp() {
		t.Fatal("third flap episode should be down")
	}

	// Successful probes inside quarantine cannot lift it.
	for range 9 {
		observe(true, time.Second)
	}
	if linkUp() {
		t.Fatal("quarantine must keep the flapping path out of routing despite successful probes")
	}
	if d := m.Select(); d.PathID != "b" {
		t.Fatalf("during quarantine routing should use stable path b, got %+v", d)
	}

	// After the cooldown, a fresh recovery streak restores the preferred path.
	observe(true, 2*time.Second)
	if linkUp() {
		t.Fatal("recovery threshold must restart after quarantine expiry")
	}
	observe(true, time.Second)
	if !linkUp() || selected() != "a" {
		t.Fatalf("post-quarantine recovery failed: linkUp=%v selected=%q", linkUp(), selected())
	}

	stats := m.Stats()
	if stats.PathDowns != 3 {
		t.Fatalf("PathDowns=%d, want exactly 3 damped down-edges", stats.PathDowns)
	}
	if stats.PathRecoveries != 3 {
		t.Fatalf("PathRecoveries=%d, want 3", stats.PathRecoveries)
	}
	if stats.Quarantines != 1 {
		t.Fatalf("Quarantines=%d, want exactly 1 quarantine entry", stats.Quarantines)
	}
	if stats.FailoverCycles != 0 || stats.STPGCalls != 0 {
		t.Fatalf("probe jitter suppression must not trigger STPG: cycles=%d stpg=%d",
			stats.FailoverCycles, stats.STPGCalls)
	}
}

// TestAllPathsDownQueueTimeout verifies that requests queue (rather than
// hitting Standby or failing permanently) when every path is unusable, and
// that QueueTimeout returns ErrQueueTimeout while no backend I/O is issued.
// The manager remains usable after paths recover.
func TestAllPathsDownQueueTimeout(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.addPath("b", 1, alua.StateNonOptimized, true)
	m := newTestManager(t, alua.Config{
		QueueTimeout:     250 * time.Millisecond,
		SwitchTimeout:    2 * time.Second,
		STPGPollInterval: 2 * time.Millisecond,
		Damp:             alua.DampConfig{FailThreshold: 1, RecoverThreshold: 1},
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized})
	addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateNonOptimized})

	m.UpdateALUAStates(map[int]alua.State{0: alua.StateUnavailable, 1: alua.StateUnavailable})
	if err := m.ReportProbeResult("a", errors.New("no route to controller")); err != nil {
		t.Fatal(err)
	}
	if err := m.ReportProbeResult("b", errors.New("no route to controller")); err != nil {
		t.Fatal(err)
	}
	if p, _ := m.GetPath("a"); p.LinkUp {
		t.Fatal("path a should be damped down")
	}

	start := time.Now()
	_, err := m.Submit(context.Background(), writeRequest(1, 0, "down"))
	elapsed := time.Since(start)
	if !errors.Is(err, alua.ErrQueueTimeout) {
		t.Fatalf("Submit error = %v, want errors.Is ErrQueueTimeout", err)
	}
	if elapsed < 200*time.Millisecond || elapsed > 3*time.Second {
		t.Fatalf("queue timeout elapsed=%v outside expected window", elapsed)
	}

	stats := m.Stats()
	if stats.Timeouts != 1 {
		t.Fatalf("Timeouts=%d, want 1", stats.Timeouts)
	}
	if stats.Dispatched != 0 {
		t.Fatalf("Dispatched=%d, want 0 while all paths down", stats.Dispatched)
	}
	if dispatches := fake.snapshotDispatches(); len(dispatches) != 0 {
		t.Fatalf("backend received %d dispatches while all paths down", len(dispatches))
	}

	// Recovery: primary controller/path returns and the manager serves again.
	m.UpdateALUAStates(map[int]alua.State{0: alua.StateOptimized})
	if err := m.ReportProbeResult("a", nil); err != nil {
		t.Fatal(err)
	}
	res, err := m.Submit(context.Background(), writeRequest(2, 0, "up"))
	if err != nil {
		t.Fatalf("Submit after recovery: %v", err)
	}
	if res.PathID != "a" {
		t.Fatalf("recovery write routed to %q, want a", res.PathID)
	}
	if got := fake.storeValue(0); got != "up" {
		t.Fatalf("store value = %q, want up", got)
	}
}

// TestTransitioningStateQueuesBriefly ensures a Transitioning port group is
// waited on (queue) and then served once it converges to Optimized, instead
// of being treated as a permanent failure or triggering an unnecessary STPG.
func TestTransitioningStateQueuesBriefly(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateTransitioning, true)
	m := newTestManager(t, alua.Config{
		QueueTimeout:     2 * time.Second,
		SwitchTimeout:    time.Second,
		STPGPollInterval: 2 * time.Millisecond,
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateTransitioning})

	d := m.Select()
	if d.OK || d.Reason != alua.ReasonTransitioning {
		t.Fatalf("initial decision = %+v, want queued-for-transition", d)
	}

	time.AfterFunc(80*time.Millisecond, func() {
		fake.setPGStates(map[int]alua.State{0: alua.StateOptimized})
		m.UpdateALUAStates(map[int]alua.State{0: alua.StateOptimized})
	})

	res, err := m.Submit(context.Background(), writeRequest(1, 0, "queued"))
	if err != nil {
		t.Fatalf("Submit during transitioning: %v", err)
	}
	if res.PathID != "a" {
		t.Fatalf("routed to %q, want a after convergence", res.PathID)
	}
	log := fake.snapshotDispatches()
	if len(log) != 1 || log[0].PGState != alua.StateOptimized {
		t.Fatalf("dispatch log = %+v, want one dispatch on Optimized state", log)
	}
	if stpgs := fake.snapshotSTPGs(); len(stpgs) != 0 {
		t.Fatalf("state convergence alone must not issue STPG, got %+v", stpgs)
	}
}

// TestRoutingPriorityHierarchy locks the selection order: Optimized first,
// Non-Optimized only after every Optimized path is down, and Standby never
// returned as a routable path.
func TestRoutingPriorityHierarchy(t *testing.T) {
	m := newTestManager(t, alua.Config{
		Damp: alua.DampConfig{FailThreshold: 1, RecoverThreshold: 1},
	}, newFakeArray())
	addMustPath(t, m, alua.PathConfig{ID: "opt1", PGID: 0, State: alua.StateOptimized, Preferred: true})
	addMustPath(t, m, alua.PathConfig{ID: "opt2", PGID: 0, State: alua.StateOptimized})
	addMustPath(t, m, alua.PathConfig{ID: "non1", PGID: 1, State: alua.StateNonOptimized})
	addMustPath(t, m, alua.PathConfig{ID: "sb1", PGID: 2, State: alua.StateStandby})

	d := m.Select()
	if !d.OK || d.PathID != "opt1" || d.Tier != alua.TierOptimized || d.Reason != alua.ReasonOptimized {
		t.Fatalf("initial selection = %+v, want opt1/optimized", d)
	}

	if err := m.ReportProbeResult("opt1", errors.New("fail")); err != nil {
		t.Fatal(err)
	}
	d = m.Select()
	if d.PathID != "opt2" || d.Tier != alua.TierOptimized {
		t.Fatalf("after opt1 down selection = %+v, want opt2 optimized", d)
	}

	if err := m.ReportProbeResult("opt2", errors.New("fail")); err != nil {
		t.Fatal(err)
	}
	d = m.Select()
	if d.PathID != "non1" || d.Tier != alua.TierNonOptimized || d.Reason != alua.ReasonNonOptimized {
		t.Fatalf("after all optimized down selection = %+v, want non1/non-optimized", d)
	}

	if err := m.ReportProbeResult("non1", errors.New("fail")); err != nil {
		t.Fatal(err)
	}
	d = m.Select()
	if d.OK || d.PathID != "" || d.Reason != alua.ReasonStandby {
		t.Fatalf("with only Standby left selection = %+v, want no route + STPG reason", d)
	}
}

// TestFailbackToPreferredPath verifies active ownership restoration: after a
// takeover to the Non-Optimized peer, explicit Failback issues STPG to the
// preferred port group and subsequent writes return to the preferred path.
func TestFailbackToPreferredPath(t *testing.T) {
	fake := newFakeArray()
	fake.TransitionDelay = 30 * time.Millisecond
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.addPath("b", 1, alua.StateNonOptimized, true)
	m := newTestManager(t, alua.Config{
		SwitchTimeout:    2 * time.Second,
		STPGPollInterval: 2 * time.Millisecond,
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
	addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateNonOptimized})

	r1, err := m.Submit(context.Background(), writeRequest(1, 0, "V1"))
	if err != nil || r1.PathID != "a" {
		t.Fatalf("primary write: res=%+v err=%v", r1, err)
	}

	// Array completes a controller takeover: PG1 becomes Optimized, PG0
	// becomes Non-Optimized (notified on both sides).
	takeover := map[int]alua.State{0: alua.StateNonOptimized, 1: alua.StateOptimized}
	fake.setPGStates(takeover)
	m.UpdateALUAStates(takeover)

	r2, err := m.Submit(context.Background(), writeRequest(2, 0, "V2"))
	if err != nil || r2.PathID != "b" || r2.Tier != alua.TierOptimized {
		t.Fatalf("failover write: res=%+v err=%v, want b/optimized", r2, err)
	}

	if err := m.Failback(context.Background()); err != nil {
		t.Fatalf("Failback: %v", err)
	}
	stpgs := fake.snapshotSTPGs()
	if len(stpgs) == 0 || stpgs[len(stpgs)-1].PGID != 0 || stpgs[len(stpgs)-1].Want != alua.StateOptimized {
		t.Fatalf("Failback STPG log = %+v, want STPG pg0 Optimized", stpgs)
	}

	r3, err := m.Submit(context.Background(), writeRequest(3, 0, "V3"))
	if err != nil || r3.PathID != "a" {
		t.Fatalf("post-failback write: res=%+v err=%v, want a", r3, err)
	}
	if got := fake.storeValue(0); got != "V3" {
		t.Fatalf("store = %q want V3", got)
	}
}

// TestReadDispatchReturnsData covers the read path and payload return.
func TestReadDispatchReturnsData(t *testing.T) {
	fake := newFakeArray()
	fake.addPath("a", 0, alua.StateOptimized, true)
	fake.setStore(7, []byte("hello-block"))
	m := newTestManager(t, alua.Config{}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized})

	res, err := m.Submit(context.Background(), &alua.Request{ID: 1, Op: alua.OpRead, LBA: 7, Length: 1})
	if err != nil {
		t.Fatalf("read: %v", err)
	}
	if string(res.Data) != "hello-block" || res.PathID != "a" {
		t.Fatalf("read result = %+v", res)
	}
}

// TestClassifyErrors locks the error classification driving retry/STPG.
func TestClassifyErrors(t *testing.T) {
	aluaChange := alua.NewALUAStateChangedSense("a")
	unitAttention := &alua.SenseError{PathID: "a", SenseKey: 0x06, ASC: 0x29, ASCQ: 0x00}
	illegal := &alua.SenseError{PathID: "a", SenseKey: 0x05, ASC: 0x20, ASCQ: 0x00}
	transport := alua.NewTransportError("a", "write", errors.New("tcp reset"))

	if !errors.Is(aluaChange, alua.ErrALUAStateChanged) {
		t.Fatal("ALUA sense must wrap ErrALUAStateChanged")
	}
	cases := []struct {
		err  error
		want alua.FailureClass
	}{
		{transport, alua.ClassTransport},
		{aluaChange, alua.ClassALUAChange},
		{unitAttention, alua.ClassUnitAttention},
		{illegal, alua.ClassFatal},
		{context.DeadlineExceeded, alua.ClassCanceled},
		{errors.New("unexpected boom"), alua.ClassFatal},
		{nil, alua.ClassFatal},
	}
	for _, tc := range cases {
		if got := alua.Classify(tc.err); got != tc.want {
			t.Errorf("Classify(%v) = %s, want %s", tc.err, got, tc.want)
		}
	}
	if !alua.Classify(transport).TriggersFailover() || !alua.Classify(aluaChange).TriggersFailover() {
		t.Fatal("transport and ALUA change classes must trigger failover/STPG")
	}
	if alua.Classify(illegal).TriggersFailover() {
		t.Fatal("fatal check condition must not trigger failover replay")
	}
}

// TestTransitionGraceBeforeNonOptimizedFallback verifies the "queue briefly on
// UA/Transitioning" rule when a Non-Optimized alternative already exists:
// the manager waits for the Optimized group's convergence grace before
// demoting, and returns to Optimized immediately if the group recovers in
// time.
func TestTransitionGraceBeforeNonOptimizedFallback(t *testing.T) {
	t.Run("grace-expires-then-nonoptimized", func(t *testing.T) {
		fake := newFakeArray()
		fake.addPath("a", 0, alua.StateOptimized, true)
		fake.addPath("b", 1, alua.StateNonOptimized, true)
		m := newTestManager(t, alua.Config{
			TransitionGrace:  300 * time.Millisecond,
			QueueTimeout:     3 * time.Second,
			STPGPollInterval: 2 * time.Millisecond,
		}, fake)
		addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
		addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateNonOptimized})

		// The preferred Optimized group enters Transitioning (ALUA change).
		fake.setPGStates(map[int]alua.State{0: alua.StateTransitioning})
		m.UpdateALUAStates(map[int]alua.State{0: alua.StateTransitioning})

		outCh := make(chan submitOutcome, 1)
		start := time.Now()
		go func() {
			res, err := m.Submit(context.Background(), writeRequest(1, 0, "G"))
			o := submitOutcome{id: 1, err: err}
			if res != nil {
				o.path, o.tier = res.PathID, res.Tier
			}
			outCh <- o
		}()

		// Well inside the grace window the request must remain queued.
		time.Sleep(120 * time.Millisecond)
		if s := m.Stats(); s.Dispatched != 0 || s.QueueDepth != 1 {
			t.Fatalf("during transition grace stats = %+v, want 0 dispatched / 1 queued", s)
		}
		select {
		case o := <-outCh:
			t.Fatalf("submit completed inside grace: %+v", o)
		case <-time.After(60 * time.Millisecond):
		}

		var o submitOutcome
		select {
		case o = <-outCh:
		case <-time.After(3 * time.Second):
			t.Fatal("grace fallback never completed")
		}
		if o.err != nil {
			t.Fatalf("submit: %v", o.err)
		}
		if o.path != "b" || o.tier != alua.TierNonOptimized {
			t.Fatalf("after grace want b/non-optimized, got path=%q tier=%s", o.path, o.tier)
		}
		if elapsed := time.Since(start); elapsed < 250*time.Millisecond {
			t.Fatalf("fallback happened after %v, shorter than the 300ms grace", elapsed)
		}
		log := fake.snapshotDispatches()
		if len(log) != 1 || log[0].PathID != "b" || log[0].PGState != alua.StateNonOptimized {
			t.Fatalf("dispatch log = %+v, want one dispatch on b/Non-Optimized", log)
		}
	})

	t.Run("recovery-within-grace-returns-optimized", func(t *testing.T) {
		fake := newFakeArray()
		fake.addPath("a", 0, alua.StateOptimized, true)
		fake.addPath("b", 1, alua.StateNonOptimized, true)
		m := newTestManager(t, alua.Config{
			TransitionGrace:  1 * time.Second,
			QueueTimeout:     3 * time.Second,
			STPGPollInterval: 2 * time.Millisecond,
		}, fake)
		addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateOptimized, Preferred: true})
		addMustPath(t, m, alua.PathConfig{ID: "b", PGID: 1, State: alua.StateNonOptimized})

		fake.setPGStates(map[int]alua.State{0: alua.StateTransitioning})
		m.UpdateALUAStates(map[int]alua.State{0: alua.StateTransitioning})

		outCh := make(chan submitOutcome, 1)
		start := time.Now()
		go func() {
			res, err := m.Submit(context.Background(), writeRequest(1, 0, "R"))
			o := submitOutcome{id: 1, err: err}
			if res != nil {
				o.path, o.tier = res.PathID, res.Tier
			}
			outCh <- o
		}()

		time.Sleep(120 * time.Millisecond)
		// Optimized group converges back before the grace expires.
		fake.setPGStates(map[int]alua.State{0: alua.StateOptimized})
		m.UpdateALUAStates(map[int]alua.State{0: alua.StateOptimized})

		select {
		case o := <-outCh:
			if o.err != nil {
				t.Fatalf("submit: %v", o.err)
			}
			if o.path != "a" || o.tier != alua.TierOptimized {
				t.Fatalf("recovery routing = path %q tier %s, want a/optimized", o.path, o.tier)
			}
		case <-time.After(3 * time.Second):
			t.Fatal("recovered request never completed")
		}
		if elapsed := time.Since(start); elapsed > 800*time.Millisecond {
			t.Fatalf("recovery took %v, expected prompt Optimized routing", elapsed)
		}
		log := fake.snapshotDispatches()
		if len(log) != 1 || log[0].PathID != "a" || log[0].PGState != alua.StateOptimized {
			t.Fatalf("dispatch log = %+v, want a/Optimized", log)
		}
		if stpgs := fake.snapshotSTPGs(); len(stpgs) != 0 {
			t.Fatalf("state convergence within grace must not issue STPG: %+v", stpgs)
		}
	})
}

// TestStandbyOnlyTriggersSTPGPromotion proves the scheduler never sends normal
// I/O to a Standby path directly: with only a Standby port group reachable,
// Submit drives an explicit STPG promotion, waits for Optimized convergence,
// and only then dispatches the request.
func TestStandbyOnlyTriggersSTPGPromotion(t *testing.T) {
	fake := newFakeArray()
	fake.TransitionDelay = 40 * time.Millisecond
	fake.addPath("a", 0, alua.StateStandby, true)
	m := newTestManager(t, alua.Config{
		QueueTimeout:     3 * time.Second,
		SwitchTimeout:    2 * time.Second,
		STPGPollInterval: 2 * time.Millisecond,
	}, fake)
	addMustPath(t, m, alua.PathConfig{ID: "a", PGID: 0, State: alua.StateStandby})

	outCh := make(chan submitOutcome, 1)
	go func() {
		res, err := m.Submit(context.Background(), writeRequest(1, 0, "S"))
		o := submitOutcome{id: 1, err: err}
		if res != nil {
			o.path, o.tier = res.PathID, res.Tier
		}
		outCh <- o
	}()

	var o submitOutcome
	select {
	case o = <-outCh:
	case <-time.After(5 * time.Second):
		t.Fatal("standby-promotion submit timed out")
	}
	if o.err != nil {
		t.Fatalf("submit: %v", o.err)
	}
	if o.path != "a" || o.tier != alua.TierOptimized {
		t.Fatalf("after promotion want a/optimized, got path=%q tier=%s", o.path, o.tier)
	}

	stpgs := fake.snapshotSTPGs()
	if len(stpgs) != 1 || stpgs[0].PGID != 0 || stpgs[0].Want != alua.StateOptimized {
		t.Fatalf("STPG log = %+v, want one STPG pg0 Optimized", stpgs)
	}
	log := fake.snapshotDispatches()
	if len(log) != 1 {
		t.Fatalf("dispatch log = %+v, want exactly one dispatch", log)
	}
	if log[0].PathID != "a" || log[0].PGState != alua.StateOptimized {
		t.Fatalf("dispatch = %+v, want a on Optimized state", log[0])
	}
	if log[0].Order < stpgs[0].Order {
		t.Fatalf("I/O dispatched at order %d before STPG at order %d (Standby misuse)",
			log[0].Order, stpgs[0].Order)
	}
	if s := m.Stats(); s.FailoverCycles != 1 {
		t.Fatalf("FailoverCycles = %d, want 1", s.FailoverCycles)
	}
}
