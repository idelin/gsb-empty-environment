package canary_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-521836a3fe/canary"
)

// ManualClock is a minimal deterministic clock example.
type ManualClock struct{ T time.Time }

func (m *ManualClock) Now() time.Time { return m.T }

func Example() {
	clock := &ManualClock{T: time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)}
	applier := canary.NewNoopApplier()

	cfg := canary.Config{
		Stages: []canary.Stage{
			{Name: "1%", CanaryWeight: 1, Warmup: 30 * time.Second, MinObservation: time.Minute, MinSamples: 50},
			{Name: "25%", CanaryWeight: 25, Warmup: 30 * time.Second, MinObservation: time.Minute, MinSamples: 50},
			{Name: "100%", CanaryWeight: 100, Warmup: 30 * time.Second, MinObservation: time.Minute, MinSamples: 50},
		},
		Metrics: []canary.MetricSpec{
			// Hard guardrail: one bad window rolls back immediately.
			{Name: "p99_latency", Kind: canary.LatencyMetric, Hard: true, Alpha: 0.01},
			// Soft metric: tolerate two consecutive bad windows, then pause.
			{Name: "error_rate", Kind: canary.ErrorRateMetric, Alpha: 0.05,
				SoftConsecutiveLimit: 2, SoftAction: canary.SoftPause},
		},
		Window:                    time.Minute,
		MaxAnalyzeDuration:        5 * time.Minute,
		CompositePassWeight:       1,
		CompositeConsecutiveLimit: 3,
		Clock:                     clock,
		Applier:                   applier,
	}

	controller, err := canary.NewController(cfg)
	if err != nil {
		panic(err)
	}

	// Initial tick applies the 1% weight and enters Warming.
	snap, _ := controller.Tick()
	fmt.Println(snap.State, snap.CanaryWeight)

	// After warmup the controller opens the first analysis window.
	clock.T = clock.T.Add(30 * time.Second)
	snap, _ = controller.Tick()
	fmt.Println(snap.State)

	// Feed matching baseline/canary evidence, then close the window.
	for i := 0; i < 60; i++ {
		_ = controller.Record(canary.Sample{Group: canary.Baseline, Latency: 100})
		_ = controller.Record(canary.Sample{Group: canary.Canary, Latency: 100})
	}
	clock.T = clock.T.Add(time.Minute)
	snap, _ = controller.Tick()
	fmt.Println(snap.State, snap.StageIndex, snap.LastReport.Decision)

	// Output:
	// Warming 1
	// Analyzing
	// Warming 1 pass
}
