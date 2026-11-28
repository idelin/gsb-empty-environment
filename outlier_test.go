package xdsbalancer

import (
	"testing"
	"time"
)

func TestSuccessRateRequiresMinimumHostsAndRequestVolume(t *testing.T) {
	t.Parallel()
	stats := map[string]HostStats{
		"good-a": {TotalRequests: 100},
		"good-b": {TotalRequests: 100},
		"bad":    {TotalRequests: 100, Failures: 100},
	}

	cfg := SuccessRateConfig{StdevFactor: 1, RequestVolume: 100, MinimumHosts: 4, EnforcingPercentage: 100}
	if got := EvaluateSuccessRate(stats, cfg); len(got) != 0 {
		t.Fatalf("insufficient hosts produced candidates: %+v", got)
	}

	cfg.MinimumHosts = 3
	got := EvaluateSuccessRate(stats, cfg)
	if len(got) != 1 || got[0].HostID != "bad" {
		t.Fatalf("candidates = %+v, want only bad", got)
	}

	cfg.RequestVolume = 200
	if got := EvaluateSuccessRate(stats, cfg); len(got) != 0 {
		t.Fatalf("insufficient volume produced candidates: %+v", got)
	}
}

func TestFailurePercentageRequiresSamples(t *testing.T) {
	t.Parallel()
	stats := map[string]HostStats{
		"a": {TotalRequests: 10, Failures: 10},
		"b": {TotalRequests: 10},
	}
	cfg := FailurePercentageConfig{Threshold: 50, RequestVolume: 100, MinimumHosts: 1, EnforcingPercentage: 100}
	if got := EvaluateFailurePercentage(stats, cfg); len(got) != 0 {
		t.Fatalf("insufficient volume produced candidates: %+v", got)
	}
	cfg.RequestVolume = 10
	got := EvaluateFailurePercentage(stats, cfg)
	if len(got) != 1 || got[0].HostID != "a" {
		t.Fatalf("candidates = %+v, want only a", got)
	}
}

func TestMaxEjectionPercentGuard(t *testing.T) {
	t.Parallel()
	cfg := OutlierConfig{
		BaseEjectionTime:    time.Second,
		MaxEjectionTime:     time.Minute,
		MaxEjectionPercent:  20,
		EnforcingPercentage: 100,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:           50,
			RequestVolume:       10,
			MinimumHosts:        1,
			EnforcingPercentage: 100,
		},
	}
	detector := NewOutlierDetector(cfg)
	now := time.Unix(1_700_000_000, 0)
	for i := 0; i < 10; i++ {
		host := string(rune('a' + i))
		if i < 5 {
			detector.SetStats(host, 10, 10)
		} else {
			detector.SetStats(host, 10, 0)
		}
	}
	events := detector.Evaluate(now)
	if len(events) != 2 {
		t.Fatalf("ejected %d hosts, want floor(20%% of 10)=2: %+v", len(events), events)
	}
}

func TestMaxEjectionPercentAllowsOneHostMinimum(t *testing.T) {
	t.Parallel()
	cfg := OutlierConfig{
		BaseEjectionTime:    time.Second,
		MaxEjectionTime:     time.Minute,
		MaxEjectionPercent:  10,
		EnforcingPercentage: 100,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:           50,
			RequestVolume:       1,
			MinimumHosts:        1,
			EnforcingPercentage: 100,
		},
	}
	detector := NewOutlierDetector(cfg)
	detector.SetStats("a", 10, 10)
	detector.SetStats("b", 10, 0)
	detector.SetStats("c", 10, 0)
	events := detector.Evaluate(time.Unix(1_700_000_000, 0))
	if len(events) != 1 {
		t.Fatalf("ejected %d hosts, want the one-host minimum", len(events))
	}
}

func TestConsecutiveEjectionMultiplierAndRecoveryDecay(t *testing.T) {
	t.Parallel()
	base := 100 * time.Millisecond
	cfg := OutlierConfig{
		BaseEjectionTime:    base,
		MaxEjectionTime:     time.Hour,
		MaxEjectionPercent:  100,
		EnforcingPercentage: 100,
		EjectionMultiplier:  1,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:           50,
			RequestVolume:       1,
			MinimumHosts:        1,
			EnforcingPercentage: 100,
		},
	}
	detector := NewOutlierDetector(cfg)
	t0 := time.Unix(1_700_000_000, 0)

	detector.SetStats("bad", 10, 10)
	detector.SetStats("good", 10, 0)
	first := detector.Evaluate(t0)
	if len(first) != 1 || first[0].Duration != base {
		t.Fatalf("first ejection = %+v, want duration %v", first, base)
	}

	t1 := t0.Add(base)
	detector.SetStats("bad", 10, 10)
	detector.SetStats("good", 10, 0)
	second := detector.Evaluate(t1)
	if len(second) != 1 || second[0].Duration != 2*base || second[0].Multiplier != 2 {
		t.Fatalf("second ejection = %+v, want duration %v multiplier 2", second, 2*base)
	}

	t2 := t1.Add(2 * base)
	detector.SetStats("bad", 10, 0)
	detector.SetStats("good", 10, 0)
	if events := detector.Evaluate(t2); len(events) != 0 {
		t.Fatalf("healthy evaluation ejected: %+v", events)
	}
	if state := detector.State("bad"); state.ConsecutiveEjections != 1 {
		t.Fatalf("consecutive ejections after recovery = %d, want 1", state.ConsecutiveEjections)
	}

	detector.SetStats("bad", 10, 0)
	detector.SetStats("good", 10, 0)
	detector.Evaluate(t2.Add(time.Second))
	if state := detector.State("bad"); state.ConsecutiveEjections != 0 {
		t.Fatalf("consecutive ejections after second recovery = %d, want 0", state.ConsecutiveEjections)
	}
}

func TestEjectionDurationCapped(t *testing.T) {
	t.Parallel()
	if got := EjectionDuration(100*time.Millisecond, 250*time.Millisecond, 3, 1); got != 250*time.Millisecond {
		t.Fatalf("duration = %v, want cap 250ms", got)
	}
}

func TestEnforcingPercentageZeroIsDryRun(t *testing.T) {
	t.Parallel()
	cfg := DefaultOutlierConfig()
	cfg.EnforcingPercentage = 0
	cfg.MaxEjectionPercent = 100
	cfg.FailurePercentage = &FailurePercentageConfig{
		Threshold:           10,
		RequestVolume:       1,
		MinimumHosts:        1,
		EnforcingPercentage: 100,
	}
	cfg.SuccessRate = nil
	detector := NewOutlierDetector(cfg)
	detector.SetStats("a", 10, 10)
	detector.SetStats("b", 10, 0)
	if events := detector.Evaluate(time.Unix(1_700_000_000, 0)); len(events) != 0 {
		t.Fatalf("dry run ejected hosts: %+v", events)
	}
}

func TestDetectorRecordAndStats(t *testing.T) {
	t.Parallel()
	detector := NewOutlierDetector(DefaultOutlierConfig())
	detector.Record("a", true)
	detector.Record("a", false)
	detector.RecordBatch("a", 8, 3)
	stats := detector.Stats("a")
	if stats.TotalRequests != 10 || stats.Failures != 4 {
		t.Fatalf("stats = %+v, want total=10 failures=4", stats)
	}
	detector.ClearStats()
	if stats := detector.Stats("a"); stats.TotalRequests != 0 {
		t.Fatalf("stats after clear = %+v", stats)
	}
}

func TestEnforcingPercentageInheritedFromAlgorithm(t *testing.T) {
	t.Parallel()
	cfg := OutlierConfig{
		BaseEjectionTime:    time.Second,
		MaxEjectionTime:     time.Minute,
		MaxEjectionPercent:  100,
		EnforcingPercentage: 100,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:     50,
			RequestVolume: 1,
			MinimumHosts:  1,
			// Zero inherits the detector-level 100%.
		},
	}
	detector := NewOutlierDetector(cfg)
	detector.SetStats("a", 10, 10)
	detector.SetStats("b", 10, 0)
	if events := detector.Evaluate(time.Unix(1_700_000_000, 0)); len(events) != 1 {
		t.Fatalf("events = %+v, want one inherited-enforcement ejection", events)
	}
}

func TestEnforcingPercentageAppliesPartialProbability(t *testing.T) {
	t.Parallel()
	cfg := OutlierConfig{
		BaseEjectionTime:    time.Second,
		MaxEjectionTime:     time.Minute,
		MaxEjectionPercent:  100,
		EnforcingPercentage: 50,
		RandomSeed:          7,
		FailurePercentage: &FailurePercentageConfig{
			Threshold:     50,
			RequestVolume: 1,
			MinimumHosts:  1,
		},
	}
	detector := NewOutlierDetector(cfg)
	for i := 0; i < 200; i++ {
		host := "host-" + string(rune(0x100+i))
		if i%2 == 0 {
			detector.SetStats(host, 10, 10)
		} else {
			detector.SetStats(host, 10, 0)
		}
	}
	events := detector.Evaluate(time.Unix(1_700_000_000, 0))
	if len(events) < 30 || len(events) > 70 {
		t.Fatalf("50%% enforcement ejected %d violating hosts, want around 50", len(events))
	}
}
