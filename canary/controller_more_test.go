package canary

import (
	"errors"
	"math/rand"
	"testing"
	"time"
)

func TestSoftConsecutiveFailuresPause(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftPause))
	_, _ = c.Tick()

	badFeed := func(r *rand.Rand) {
		for i := 0; i < 30; i++ {
			if err := c.Record(Sample{Group: Baseline, Latency: 100 + r.NormFloat64(), IsError: false}); err != nil {
				t.Fatal(err)
			}
			if err := c.Record(Sample{Group: Canary, Latency: 100 + r.NormFloat64(), IsError: true}); err != nil {
				t.Fatal(err)
			}
		}
	}

	first := runWindow(t, c, clock, badFeed)
	if first.State != Analyzing {
		t.Fatalf("first soft failure should keep analyzing, got %s", first.State)
	}
	second := runWindow(t, c, clock, badFeed)
	if second.State != Paused {
		t.Fatalf("expected Paused after consecutive limit, got %s", second.State)
	}
	if second.LastReport == nil || second.LastReport.SoftLimitExceeded != "errors" {
		t.Fatalf("soft limit not reported: %+v", second.LastReport)
	}
	if applier.zeroSeen {
		t.Fatalf("pause action must not zero canary weight")
	}
}

func TestSoftRollbackActionZerosWeight(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftRollback))
	_, _ = c.Tick()

	badFeed := func(r *rand.Rand) {
		for i := 0; i < 30; i++ {
			_ = c.Record(Sample{Group: Baseline, Latency: 100 + r.NormFloat64()})
			_ = c.Record(Sample{Group: Canary, Latency: 100 + r.NormFloat64(), IsError: true})
		}
	}

	runWindow(t, c, clock, badFeed)
	snap := runWindow(t, c, clock, badFeed)
	if snap.State != Aborted {
		t.Fatalf("expected rollback to latch into Aborted, got %s", snap.State)
	}
	if !applier.zeroSeen {
		t.Fatalf("soft rollback must zero canary weight")
	}
}

func TestIdempotentTicksAndStaleWindowEvents(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftPause))

	s1, _ := c.Tick()
	s2, _ := c.Tick()
	s3, _ := c.Tick()
	if s1.State != Warming || s2.State != Warming || s3.State != Warming {
		t.Fatalf("non-idempotent initial ticks: %s %s %s", s1.State, s2.State, s3.State)
	}
	nEvents := len(c.Events())
	_, _ = c.Tick()
	if len(c.Events()) != nEvents {
		t.Fatalf("duplicate events emitted on frozen clock")
	}

	clock.Advance(time.Second)
	_, _ = c.Tick() // -> Analyzing
	if _, err := c.CloseWindow(); !errors.Is(err, ErrWindowNotDue) {
		t.Fatalf("early CloseWindow err=%v, want ErrWindowNotDue", err)
	}

	r := rand.New(rand.NewSource(99))
	recordHealthy(t, c, r, 20, 0.01)
	clock.Advance(time.Second)
	report, err := c.CloseWindow()
	if err != nil || report.Decision != WindowPass {
		t.Fatalf("first close: decision=%v err=%v", report, err)
	}
	if _, err := c.CloseWindow(); !errors.Is(err, ErrWindowClosed) {
		t.Fatalf("duplicate CloseWindow err=%v, want ErrWindowClosed", err)
	}

	clock.mu.Lock()
	clock.t = clock.t.Add(-time.Hour)
	clock.mu.Unlock()
	if _, err := c.Tick(); !errors.Is(err, ErrStaleEvent) {
		t.Fatalf("backwards tick err=%v, want ErrStaleEvent", err)
	}
}

func TestWarmupSamplesExcludedFromAnalysis(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	c, _ := NewController(testConfig(clock, applier, SoftPause))
	_, _ = c.Tick()

	for i := 0; i < 20; i++ {
		if err := c.Record(Sample{Group: Canary, Latency: 1e6}); err != nil {
			t.Fatal(err)
		}
	}
	snap := runWindow(t, c, clock, func(r *rand.Rand) {
		recordHealthy(t, c, r, 20, 0.01)
	})
	if snap.State != Warming || snap.StageIndex != 1 {
		t.Fatalf("warmup samples leaked into analysis: state=%s stage=%d", snap.State, snap.StageIndex)
	}
}

func TestDeterministicReplay(t *testing.T) {
	build := func() (*Controller, *fakeClock, *recordingApplier) {
		clock := newFakeClock()
		applier := &recordingApplier{}
		c, err := NewController(testConfig(clock, applier, SoftPause))
		if err != nil {
			t.Fatal(err)
		}
		return c, clock, applier
	}

	runScript := func() []Event {
		c, clock, _ := build()
		_, _ = c.Tick()
		for stage := 0; stage < 3; stage++ {
			runWindow(t, c, clock, func(r *rand.Rand) {
				recordHealthy(t, c, r, 20, 0.02)
			})
		}
		return c.Events()
	}

	first := runScript()
	second := runScript()
	if len(first) != len(second) {
		t.Fatalf("event stream length differs: %d vs %d", len(first), len(second))
	}
	for i := range first {
		if first[i] != second[i] {
			t.Fatalf("non-deterministic event at %d:\n%+v\n%+v", i, first[i], second[i])
		}
	}
}

func TestWeightedCompositeWithMixedMetrics(t *testing.T) {
	clock := newFakeClock()
	applier := &recordingApplier{}
	cfg := testConfig(clock, applier, SoftPause)
	cfg.Metrics = []MetricSpec{
		{Name: "latency", Kind: LatencyMetric, Hard: true, Alpha: 0.05, Weight: 1},
		{Name: "softA", Kind: CustomDistributionMetric, Alpha: 0.05, Weight: 3,
			SoftConsecutiveLimit: 5, SoftAction: SoftPause},
		{Name: "softB", Kind: CustomDistributionMetric, Alpha: 0.05, Weight: 1,
			SoftConsecutiveLimit: 5, SoftAction: SoftPause},
	}
	// 75% of soft weight must pass: softA alone is enough.
	cfg.CompositePassWeight = 0.75
	c, err := NewController(cfg)
	if err != nil {
		t.Fatal(err)
	}
	_, _ = c.Tick()

	snap := runWindow(t, c, clock, func(r *rand.Rand) {
		for i := 0; i < 20; i++ {
			_ = c.Record(Sample{
				Group:   Baseline,
				Latency: 100 + r.NormFloat64(),
				Custom:  map[string]float64{"softA": 50, "softB": 50 + r.NormFloat64()},
			})
			_ = c.Record(Sample{
				Group:   Canary,
				Latency: 100 + r.NormFloat64(),
				// softA exactly identical (passes), softB strongly regressed.
				Custom: map[string]float64{"softA": 50, "softB": 90 + r.NormFloat64()},
			})
		}
	})
	if snap.State != Warming || snap.StageIndex != 1 {
		t.Fatalf("weighted composite should pass with softA carrying 3/4 weight, got state=%s stage=%d", snap.State, snap.StageIndex)
	}
}

func TestConfigValidationRejectsBadSpecs(t *testing.T) {
	clock := newFakeClock()
	base := testConfig(clock, &recordingApplier{}, SoftPause)

	bad := base
	bad.Stages = nil
	if _, err := NewController(bad); err == nil {
		t.Fatal("expected error for empty stages")
	}

	bad = base
	bad.Stages = []Stage{
		{CanaryWeight: 50, Warmup: time.Second, MinObservation: time.Second, MinSamples: 1},
		{CanaryWeight: 10, Warmup: time.Second, MinObservation: time.Second, MinSamples: 1},
	}
	if _, err := NewController(bad); err == nil {
		t.Fatal("expected error for decreasing weights")
	}

	bad = base
	bad.Metrics[0].Alpha = 2
	if _, err := NewController(bad); err == nil {
		t.Fatal("expected error for invalid alpha")
	}
}
