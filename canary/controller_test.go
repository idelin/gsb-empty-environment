package canary

import (
	"errors"
	"math/rand"
	"sync"
	"testing"
	"time"
)

type fakeClock struct {
	mu sync.Mutex
	t  time.Time
}

func newFakeClock() *fakeClock {
	return &fakeClock{t: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
}

func (f *fakeClock) Now() time.Time {
	f.mu.Lock()
	defer f.mu.Unlock()
	return f.t
}

func (f *fakeClock) Advance(d time.Duration) {
	f.mu.Lock()
	defer f.mu.Unlock()
	f.t = f.t.Add(d)
}

type recordingApplier struct {
	mu       sync.Mutex
	zeroSeen bool
	weights  []int
}

func (a *recordingApplier) ApplyWeight(pct, _ int, _ time.Time) error {
	a.mu.Lock()
	defer a.mu.Unlock()
	a.weights = append(a.weights, pct)
	if pct == 0 {
		a.zeroSeen = true
	}
	return nil
}

func testConfig(clock Clock, applier WeightApplier, softAction SoftAction) Config {
	return Config{
		Stages: []Stage{
			{Name: "s1", CanaryWeight: 1, Warmup: time.Second, MinObservation: time.Second, MinSamples: 10},
			{Name: "s2", CanaryWeight: 5, Warmup: time.Second, MinObservation: time.Second, MinSamples: 10},
			{Name: "s3", CanaryWeight: 25, Warmup: time.Second, MinObservation: time.Second, MinSamples: 10},
			{Name: "s4", CanaryWeight: 50, Warmup: time.Second, MinObservation: time.Second, MinSamples: 10},
			{Name: "s5", CanaryWeight: 100, Warmup: time.Second, MinObservation: time.Second, MinSamples: 10},
		},
		Metrics: []MetricSpec{
			{Name: "latency", Kind: LatencyMetric, Hard: true, Alpha: 0.05, Weight: 1},
			{Name: "errors", Kind: ErrorRateMetric, Alpha: 0.05, Weight: 1,
				SoftConsecutiveLimit: 2, SoftAction: softAction},
		},
		Window:                    time.Second,
		MaxAnalyzeDuration:        3 * time.Second,
		CompositePassWeight:       1,
		CompositeConsecutiveLimit: 3,
		CompositeAction:           softAction,
		Clock:                     clock,
		Applier:                   applier,
	}
}

func recordHealthy(t *testing.T, c *Controller, r *rand.Rand, n int, errRate float64) {
	t.Helper()
	for i := 0; i < n; i++ {
		baseErr := r.Float64() < errRate
		canErr := r.Float64() < errRate
		if err := c.Record(Sample{Group: Baseline, Latency: r.NormFloat64()*10 + 100, IsError: baseErr}); err != nil {
			t.Fatalf("record baseline: %v", err)
		}
		if err := c.Record(Sample{Group: Canary, Latency: r.NormFloat64()*10 + 100, IsError: canErr}); err != nil {
			t.Fatalf("record canary: %v", err)
		}
	}
}

func runWindow(t *testing.T, c *Controller, clock *fakeClock, feed func(r *rand.Rand)) Snapshot {
	t.Helper()
	clock.Advance(time.Second) // warmup
	if _, err := c.Tick(); err != nil {
		t.Fatalf("warmup tick: %v", err)
	}
	r := rand.New(rand.NewSource(42))
	feed(r)
	clock.Advance(time.Second) // window
	snap, err := c.Tick()
	if err != nil {
		t.Fatalf("window tick: %v", err)
	}
	return snap
}

func TestControllerFullRolloutHappyPath(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, err := NewController(testConfig(clock, applier, SoftPause))
	if err != nil {
		t.Fatalf("config: %v", err)
	}

	snap, err := c.Tick()
	if err != nil {
		t.Fatalf("initial tick: %v", err)
	}
	if snap.State != Warming || snap.CanaryWeight != 1 {
		t.Fatalf("unexpected initial state %+v", snap)
	}

	wantWeights := []int{5, 25, 50, 100, 100}
	for stage := 0; stage < 5; stage++ {
		snap = runWindow(t, c, clock, func(r *rand.Rand) {
			recordHealthy(t, c, r, 20, 0.02)
		})
		if snap.CanaryWeight != wantWeights[stage] {
			t.Fatalf("stage %d weight=%d want %d (state=%s)", stage, snap.CanaryWeight, wantWeights[stage], snap.State)
		}
	}
	if snap.State != Completed {
		t.Fatalf("expected Completed, got %s", snap.State)
	}
	if applier.weights[len(applier.weights)-1] != 100 {
		t.Fatalf("final applied weight %v", applier.weights)
	}
}

func TestHardGuardrailRollsBackAtomicallyAndLocks(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftPause))
	_, _ = c.Tick()

	snap := runWindow(t, c, clock, func(r *rand.Rand) {
		for i := 0; i < 20; i++ {
			if err := c.Record(Sample{Group: Baseline, Latency: 100 + r.NormFloat64()}); err != nil {
				t.Fatal(err)
			}
			if err := c.Record(Sample{Group: Canary, Latency: 130 + r.NormFloat64()}); err != nil {
				t.Fatal(err)
			}
		}
	})

	if snap.State != RollingBack {
		t.Fatalf("expected RollingBack, got %s", snap.State)
	}
	if snap.LastReport == nil || snap.LastReport.HardFailed != "latency" {
		t.Fatalf("hard failure not reported: %+v", snap.LastReport)
	}
	if !applier.zeroSeen {
		t.Fatalf("canary weight was never reset to zero")
	}
	if got := applier.weights[len(applier.weights)-1]; got != 0 {
		t.Fatalf("last applied weight = %d, want 0", got)
	}

	clock.Advance(time.Second)
	snap, err := c.Tick()
	if err != nil || snap.State != Aborted {
		t.Fatalf("expected Aborted without error, got state=%s err=%v", snap.State, err)
	}
	if _, err := c.Tick(); !errors.Is(err, ErrLocked) {
		t.Fatalf("tick after abort err=%v, want ErrLocked", err)
	}
	if err := c.Record(Sample{Group: Canary, Latency: 1}); !errors.Is(err, ErrLocked) {
		t.Fatalf("record after rollback err=%v, want ErrLocked", err)
	}
	if _, err := c.CloseWindow(); !errors.Is(err, ErrLocked) {
		t.Fatalf("stale window err=%v, want ErrLocked", err)
	}
	if _, err := c.Resume(); !errors.Is(err, ErrLocked) {
		t.Fatalf("resume after rollback err=%v, want ErrLocked", err)
	}
}

func TestInsufficientSamplesExtendThenPauseOnTimeout(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftPause))
	_, _ = c.Tick()

	snap := runWindow(t, c, clock, func(r *rand.Rand) {
		if err := c.Record(Sample{Group: Baseline, Latency: 100}); err != nil {
			t.Fatal(err)
		}
		if err := c.Record(Sample{Group: Canary, Latency: 100}); err != nil {
			t.Fatal(err)
		}
	})
	if snap.State != Analyzing || snap.WindowIndex != 1 {
		t.Fatalf("expected extended window, got state=%s window=%d", snap.State, snap.WindowIndex)
	}

	for i := 0; i < 2; i++ {
		clock.Advance(time.Second)
		snap, _ = c.Tick()
	}
	if snap.State != Paused {
		t.Fatalf("expected Paused after budget exhaustion, got %s", snap.State)
	}
	if snap.PausedReason == "" {
		t.Fatalf("missing pause reason")
	}

	snap, err := c.Resume()
	if err != nil || snap.State != Analyzing {
		t.Fatalf("resume failed state=%s err=%v", snap.State, err)
	}
	snap = runWindow(t, c, clock, func(r *rand.Rand) {
		recordHealthy(t, c, r, 20, 0.01)
	})
	if snap.State != Warming || snap.StageIndex != 1 {
		t.Fatalf("expected promotion to stage 2 Warming, got state=%s stage=%d", snap.State, snap.StageIndex)
	}
}
