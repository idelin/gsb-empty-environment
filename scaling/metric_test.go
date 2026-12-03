package scaling_test

import (
	"context"
	"errors"
	"testing"

	"prescreen.local/ps-233042baa9/scaling"
)

func TestCeilRatio(t *testing.T) {
	cases := []struct {
		name   string
		value  float64
		target float64
		want   int
	}{
		{name: "exact multiple", value: 100, target: 10, want: 10},
		{name: "remainder rounds up", value: 101, target: 10, want: 11},
		{name: "fraction below one rounds to one", value: 0.1, target: 10, want: 1},
		{name: "integer division remainder", value: 5, target: 2, want: 3},
		{name: "zero value", value: 0, target: 10, want: 0},
		{name: "negative value", value: -5, target: 10, want: 0},
		{name: "zero target guarded", value: 100, target: 0, want: 0},
		{name: "negative target guarded", value: 100, target: -2, want: 0},
	}
	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			if got := scaling.CeilRatio(tc.value, tc.target); got != tc.want {
				t.Fatalf("CeilRatio(%v, %v) = %d, want %d", tc.value, tc.target, got, tc.want)
			}
		})
	}
}

func TestAggregate_MultiScalerMaxAndPhaseSeparation(t *testing.T) {
	cfg := scaling.Config{MaxReplicaCount: 20, MinReplicaCount: 0, Fallback: scaling.FallbackIgnore}
	results := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue-depth", IsActive: true, Value: 250, TargetValue: 50}}, // ceil=5
		{Sample: scaling.Sample{Name: "cpu-avg", IsActive: false, Value: 100, TargetValue: 30}},    // ceil=4
		{Sample: scaling.Sample{Name: "queue-shard", IsActive: true, Value: 1, TargetValue: 100}},  // ceil=1
	}
	agg := scaling.Aggregate(cfg, results)

	if agg.Phase != scaling.PhaseActive || !agg.Active {
		t.Fatalf("phase = %s active=%v, want Active/true", agg.Phase, agg.Active)
	}
	if agg.DesiredRaw != 5 {
		t.Fatalf("DesiredRaw = %d, want max(5,4,1)=5", agg.DesiredRaw)
	}
	if agg.HealthyCount != 3 || agg.ErrorCount != 0 {
		t.Fatalf("counts healthy=%d errors=%d", agg.HealthyCount, agg.ErrorCount)
	}
	if len(agg.Contributions) != 3 {
		t.Fatalf("contributions = %d, want 3", len(agg.Contributions))
	}

	// 关键分离：全部 IsActive=false 时相位为 Inactive，但数值通道仍给出 ceil 期望。
	inactiveWithMetrics := []scaling.Result{
		{Sample: scaling.Sample{Name: "cpu-avg", IsActive: false, Value: 100, TargetValue: 30}},
	}
	agg2 := scaling.Aggregate(cfg, inactiveWithMetrics)
	if agg2.Phase != scaling.PhaseInactive || agg2.Active {
		t.Fatalf("phase = %s active=%v, want Inactive/false", agg2.Phase, agg2.Active)
	}
	if agg2.DesiredRaw != 4 {
		t.Fatalf("inactive numeric DesiredRaw = %d, want 4", agg2.DesiredRaw)
	}
}

func TestAggregate_ErrorFallbackIgnore(t *testing.T) {
	cfg := scaling.Config{MaxReplicaCount: 20, Fallback: scaling.FallbackIgnore}
	results := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue", IsActive: true, Value: 40, TargetValue: 10}},
		{Sample: scaling.Sample{Name: "missing-metric"}, Err: errors.New("single sample fetch timeout")},
	}
	agg := scaling.Aggregate(cfg, results)

	if agg.Phase != scaling.PhaseActive || agg.DesiredRaw != 4 {
		t.Fatalf("ignore fallback agg phase=%s desired=%d, want Active/4", agg.Phase, agg.DesiredRaw)
	}
	if agg.ErrorCount != 1 || agg.IgnoredErrors != 1 {
		t.Fatalf("error=%d ignored=%d, want 1/1", agg.ErrorCount, agg.IgnoredErrors)
	}
	if !agg.Contributions[1].Ignored || agg.Contributions[1].Status != scaling.StatusError {
		t.Fatalf("error contribution not marked ignored: %+v", agg.Contributions[1])
	}

	// 全部 Scaler 失败且 ignore：无有效信号 -> Unknown（状态机据此 Hold）。
	allFailed := []scaling.Result{
		{Sample: scaling.Sample{Name: "a"}, Err: errors.New("down")},
		{Sample: scaling.Sample{Name: "b"}, Err: errors.New("down")},
	}
	aggAll := scaling.Aggregate(cfg, allFailed)
	if aggAll.Phase != scaling.PhaseUnknown || aggAll.Active || aggAll.DesiredRaw != 0 {
		t.Fatalf("all-failed ignore agg = %+v, want Unknown/0/0", aggAll)
	}
}

func TestAggregate_ErrorFallbackMax(t *testing.T) {
	cfg := scaling.Config{MaxReplicaCount: 20, Fallback: scaling.FallbackMax}
	results := []scaling.Result{
		{Sample: scaling.Sample{Name: "queue", IsActive: false, Value: 0, TargetValue: 10}},
		{Sample: scaling.Sample{Name: "missing-metric"}, Err: errors.New("sample missing")},
	}
	agg := scaling.Aggregate(cfg, results)

	if agg.Phase != scaling.PhaseActive || !agg.Active {
		t.Fatalf("max fallback phase=%s active=%v, want Active", agg.Phase, agg.Active)
	}
	if agg.DesiredRaw != 20 {
		t.Fatalf("max fallback DesiredRaw = %d, want MaxReplicaCount 20", agg.DesiredRaw)
	}
	if len(agg.MaxFallback) != 1 || agg.MaxFallback[0] != "missing-metric" {
		t.Fatalf("MaxFallback = %v, want [missing-metric]", agg.MaxFallback)
	}
	fallbackContrib := agg.Contributions[1]
	if !fallbackContrib.FallbackMax || !fallbackContrib.Active || fallbackContrib.Desired != 20 {
		t.Fatalf("fallback contribution wrong: %+v", fallbackContrib)
	}
}

func TestPollAll_HalfFailureAndPanicIsolation(t *testing.T) {
	scalers := []scaling.Scaler{
		&fakeScaler{name: "queue", sample: scaling.Sample{Name: "queue", IsActive: true, Value: 10, TargetValue: 2}},
		&fakeScaler{name: "broken", err: errors.New("rpc unavailable")},
		&fakeScaler{name: "panicky", panicOn: true},
	}
	results := scaling.PollAll(context.Background(), scalers)
	if len(results) != 3 {
		t.Fatalf("results len = %d, want 3", len(results))
	}
	if results[0].Sample.Name != "queue" || !results[0].Sample.IsActive {
		t.Fatalf("healthy result wrong: %+v", results[0])
	}
	if results[1].Err == nil {
		t.Fatal("broken scaler should produce Error result")
	}
	if results[2].Err == nil {
		t.Fatal("panicking scaler should be captured as Error result, not crash PollAll")
	}
}
