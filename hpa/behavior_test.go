package hpa

import (
	"errors"
	"fmt"
	"testing"
	"time"
)

func testPods(count int) []Pod {
	pods := make([]Pod, 0, count)
	for i := 0; i < count; i++ {
		pods = append(pods, Pod{Name: fmt.Sprintf("p%d", i), Phase: PodRunning, Ready: true})
	}
	return pods
}

// podsMetricFor produces a Pods metric whose max-reduced recommendation is
// exactly "desired" for a workload of "current" replicas. Every pod has an
// observation (possibly zero), so no missing-pod path is involved.
func podsMetricFor(current, desired int32) ([]Pod, Metric) {
	pods := testPods(int(current))
	values := make(map[string]float64, len(pods))
	for _, pod := range pods {
		values[pod.Name] = 0
	}
	if len(pods) > 0 {
		values[pods[0].Name] = float64(desired) * 100
	}
	return pods, Metric{Spec: PodsAverageValue("q", 100), PodValues: values}
}

func objectAverageFor(desired int32) Metric {
	return Metric{Spec: ObjectAverageValue("q", 100), Value: float64(desired) * 100}
}

func newTestEngine(t *testing.T, cfg Config) *Engine {
	t.Helper()
	if cfg.Tolerance == 0 {
		cfg.Tolerance = -1
	}
	engine, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine() error = %v", err)
	}
	return engine
}

func mustDecide(t *testing.T, engine *Engine, now time.Time, current int32, pods []Pod, metric Metric) Decision {
	t.Helper()
	decision, err := engine.Decide(Request{
		Now:             now,
		CurrentReplicas: current,
		Pods:            pods,
		Metrics:         []Metric{metric},
	})
	if err != nil {
		t.Fatalf("Decide() error = %v", err)
	}
	return decision
}

func TestScaleDownStabilizationUsesMaximum(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleDown: ScalingRules{StabilizationWindowSeconds: 300},
		},
	})

	pods, metric := podsMetricFor(10, 4)
	d := mustDecide(t, engine, testNow, 10, pods, metric)
	if d.DesiredReplicas != 4 {
		t.Fatalf("first desired = %d, want 4", d.DesiredReplicas)
	}

	// A lower recommendation arrives 60s later. The 300s window still contains
	// the recommendation of 4, so the maximum keeps the workload at 4.
	pods, metric = podsMetricFor(4, 1)
	d = mustDecide(t, engine, testNow.Add(60*time.Second), 4, pods, metric)
	if d.DesiredReplicas != 4 {
		t.Fatalf("stabilized desired = %d, want 4", d.DesiredReplicas)
	}

	// Once the old sample expires the new recommendation is used.
	pods, metric = podsMetricFor(4, 1)
	d = mustDecide(t, engine, testNow.Add(301*time.Second), 4, pods, metric)
	if d.DesiredReplicas != 1 {
		t.Fatalf("post-window desired = %d, want 1", d.DesiredReplicas)
	}
}

func TestScaleUpStabilizationUsesMinimum(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{StabilizationWindowSeconds: 60},
		},
	})

	pods, metric := podsMetricFor(2, 8)
	d := mustDecide(t, engine, testNow, 2, pods, metric)
	if d.DesiredReplicas != 8 {
		t.Fatalf("first desired = %d, want 8", d.DesiredReplicas)
	}

	// The minimum recommendation inside the window is still 8, which is the
	// current count, so the burst to 20 is suppressed.
	pods, metric = podsMetricFor(8, 20)
	d = mustDecide(t, engine, testNow.Add(10*time.Second), 8, pods, metric)
	if d.DesiredReplicas != 8 {
		t.Fatalf("stabilized desired = %d, want 8", d.DesiredReplicas)
	}

	// After the 60s window the earlier recommendation expires and 20 wins.
	pods, metric = podsMetricFor(8, 20)
	d = mustDecide(t, engine, testNow.Add(61*time.Second), 8, pods, metric)
	if d.DesiredReplicas != 20 {
		t.Fatalf("post-window desired = %d, want 20", d.DesiredReplicas)
	}
}

func TestStabilizationWindowZeroUsesCurrentRecommendation(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior:    &Behavior{},
	})

	pods, metric := podsMetricFor(10, 4)
	if d := mustDecide(t, engine, testNow, 10, pods, metric); d.DesiredReplicas != 4 {
		t.Fatalf("first desired = %d, want 4", d.DesiredReplicas)
	}
	pods, metric = podsMetricFor(4, 2)
	if d := mustDecide(t, engine, testNow.Add(time.Second), 4, pods, metric); d.DesiredReplicas != 2 {
		t.Fatalf("second desired = %d, want 2", d.DesiredReplicas)
	}
}

func TestStabilizationHistoriesAreIndependent(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp:   ScalingRules{StabilizationWindowSeconds: 300},
			ScaleDown: ScalingRules{StabilizationWindowSeconds: 300},
		},
	})

	pods, metric := podsMetricFor(10, 4)
	mustDecide(t, engine, testNow, 10, pods, metric)
	if got := len(engine.ScaleUpRecommendations()); got != 0 {
		t.Fatalf("scale-up history = %d, want 0 after a downscale", got)
	}
	if got := len(engine.ScaleDownRecommendations()); got != 1 {
		t.Fatalf("scale-down history = %d, want 1", got)
	}

	pods, metric = podsMetricFor(4, 8)
	mustDecide(t, engine, testNow.Add(time.Second), 4, pods, metric)
	if got := len(engine.ScaleUpRecommendations()); got != 1 {
		t.Fatalf("scale-up history = %d, want 1", got)
	}
	if got := len(engine.ScaleDownRecommendations()); got != 1 {
		t.Fatalf("scale-down history = %d, want 1", got)
	}
}

func TestScaleUpPoliciesSelectMaxAndRollingQuota(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{
				SelectPolicy: SelectMax,
				Policies: []ScalingPolicy{
					{Type: PodsPolicy, Value: 4, PeriodSeconds: 60},
					{Type: PercentPolicy, Value: 50, PeriodSeconds: 60},
				},
			},
		},
	})

	pods, metric := podsMetricFor(10, 30)
	d := mustDecide(t, engine, testNow, 10, pods, metric)
	// Pods: 10+4=14. Percent: ceil(10*1.5)=15. Max => 15.
	if d.DesiredReplicas != 15 || !d.PoliciesLimited {
		t.Fatalf("desired = %d limited = %v, want 15/true", d.DesiredReplicas, d.PoliciesLimited)
	}

	// 5 pods were already added inside the 60s period, so the period-start
	// base is 10 again and the quota permits no further change.
	pods, metric = podsMetricFor(15, 30)
	d = mustDecide(t, engine, testNow.Add(10*time.Second), 15, pods, metric)
	if d.DesiredReplicas != 15 {
		t.Fatalf("within-period desired = %d, want 15", d.DesiredReplicas)
	}

	// After the period expires the quota is based on the new current count.
	pods, metric = podsMetricFor(15, 30)
	d = mustDecide(t, engine, testNow.Add(61*time.Second), 15, pods, metric)
	if d.DesiredReplicas != 23 {
		t.Fatalf("post-period desired = %d, want 23", d.DesiredReplicas)
	}
}

func TestScaleUpPoliciesSelectMin(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{
				SelectPolicy: SelectMin,
				Policies: []ScalingPolicy{
					{Type: PodsPolicy, Value: 4, PeriodSeconds: 60},
					{Type: PercentPolicy, Value: 50, PeriodSeconds: 60},
				},
			},
		},
	})

	pods, metric := podsMetricFor(10, 30)
	d := mustDecide(t, engine, testNow, 10, pods, metric)
	// Min(14, 15) = 14.
	if d.DesiredReplicas != 14 {
		t.Fatalf("desired = %d, want 14", d.DesiredReplicas)
	}

	pods, metric = podsMetricFor(14, 30)
	d = mustDecide(t, engine, testNow.Add(5*time.Second), 14, pods, metric)
	if d.DesiredReplicas != 14 {
		t.Fatalf("within-period desired = %d, want 14", d.DesiredReplicas)
	}
}

func TestScaleUpPoliciesDisabled(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{SelectPolicy: SelectDisabled},
		},
	})

	pods, metric := podsMetricFor(10, 30)
	d := mustDecide(t, engine, testNow, 10, pods, metric)
	if d.DesiredReplicas != 10 || !d.PoliciesDisabled {
		t.Fatalf("desired = %d disabled = %v, want 10/true", d.DesiredReplicas, d.PoliciesDisabled)
	}
	if len(engine.Events()) != 0 {
		t.Fatalf("events = %d, want 0", len(engine.Events()))
	}
}

func TestScaleDownPoliciesSelectMaxAndRollingQuota(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleDown: ScalingRules{
				SelectPolicy: SelectMax,
				Policies: []ScalingPolicy{
					{Type: PodsPolicy, Value: 4, PeriodSeconds: 60},
					{Type: PercentPolicy, Value: 50, PeriodSeconds: 60},
				},
			},
		},
	})

	pods, metric := podsMetricFor(20, 5)
	d := mustDecide(t, engine, testNow, 20, pods, metric)
	// Pods: 20-4=16. Percent: floor(20*0.5)=10. Max change => 10.
	if d.DesiredReplicas != 10 || !d.PoliciesLimited {
		t.Fatalf("desired = %d limited = %v, want 10/true", d.DesiredReplicas, d.PoliciesLimited)
	}

	// 10 pods were removed in the period, so period-start is back to 20 and no
	// further removal is allowed.
	pods, metric = podsMetricFor(10, 0)
	d = mustDecide(t, engine, testNow.Add(10*time.Second), 10, pods, metric)
	if d.DesiredReplicas != 10 {
		t.Fatalf("within-period desired = %d, want 10", d.DesiredReplicas)
	}

	// After the period, the base is the current 10.
	pods, metric = podsMetricFor(10, 0)
	d = mustDecide(t, engine, testNow.Add(61*time.Second), 10, pods, metric)
	if d.DesiredReplicas != 5 {
		t.Fatalf("post-period desired = %d, want 5", d.DesiredReplicas)
	}
}

func TestScaleDownPoliciesSelectMin(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleDown: ScalingRules{
				SelectPolicy: SelectMin,
				Policies: []ScalingPolicy{
					{Type: PodsPolicy, Value: 4, PeriodSeconds: 60},
					{Type: PercentPolicy, Value: 50, PeriodSeconds: 60},
				},
			},
		},
	})

	pods, metric := podsMetricFor(20, 5)
	d := mustDecide(t, engine, testNow, 20, pods, metric)
	// Min change => max(16, 10) = 16.
	if d.DesiredReplicas != 16 {
		t.Fatalf("desired = %d, want 16", d.DesiredReplicas)
	}

	pods, metric = podsMetricFor(16, 5)
	d = mustDecide(t, engine, testNow.Add(5*time.Second), 16, pods, metric)
	if d.DesiredReplicas != 16 {
		t.Fatalf("within-period desired = %d, want 16", d.DesiredReplicas)
	}
}

func TestScaleDownPoliciesDisabled(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleDown: ScalingRules{SelectPolicy: SelectDisabled},
		},
	})

	pods, metric := podsMetricFor(20, 5)
	d := mustDecide(t, engine, testNow, 20, pods, metric)
	if d.DesiredReplicas != 20 || !d.PoliciesDisabled {
		t.Fatalf("desired = %d disabled = %v, want 20/true", d.DesiredReplicas, d.PoliciesDisabled)
	}
}

func TestPoliciesUsePeriodStartReplicas(t *testing.T) {
	now := testNow

	downRules := ScalingRules{
		SelectPolicy: SelectMax,
		Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 50, PeriodSeconds: 60}},
	}

	// A scale-down from 20 to 10 ten seconds ago means the period started at
	// 20, so 50% permits 10, not 5.
	downEvents := []ScaleEvent{{Time: now.Add(-10 * time.Second), FromReplicas: 20, ToReplicas: 10}}
	if limit := ScaleDownLimit(10, downEvents, downRules, now); limit.Replicas != 10 {
		t.Fatalf("scale-down limit = %d, want 10", limit.Replicas)
	}
	if limit := ScaleDownLimit(10, nil, downRules, now); limit.Replicas != 5 {
		t.Fatalf("scale-down limit without history = %d, want 5", limit.Replicas)
	}

	upRules := ScalingRules{
		SelectPolicy: SelectMax,
		Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 100, PeriodSeconds: 60}},
	}

	// A scale-up from 10 to 20 ten seconds ago means the period started at 10,
	// so 100% permits 20 (the current count, i.e. no more growth). Without the
	// history the period starts at 20 and 100% would permit 40.
	upEvents := []ScaleEvent{{Time: now.Add(-10 * time.Second), FromReplicas: 10, ToReplicas: 20}}
	if limit := ScaleUpLimit(20, upEvents, upRules, now); limit.Replicas != 20 {
		t.Fatalf("scale-up limit = %d, want 20", limit.Replicas)
	}
	if limit := ScaleUpLimit(20, nil, upRules, now); limit.Replicas != 40 {
		t.Fatalf("scale-up limit without history = %d, want 40", limit.Replicas)
	}

	// The window is inclusive at the left edge.
	edgeEvents := []ScaleEvent{{Time: now.Add(-60 * time.Second), FromReplicas: 10, ToReplicas: 20}}
	if limit := ScaleUpLimit(20, edgeEvents, upRules, now); limit.Replicas != 20 {
		t.Fatalf("edge scale-up limit = %d, want 20", limit.Replicas)
	}

	// ... and excludes events one nanosecond before the edge.
	oldEvents := []ScaleEvent{{Time: now.Add(-60*time.Second - time.Nanosecond), FromReplicas: 10, ToReplicas: 20}}
	if limit := ScaleUpLimit(20, oldEvents, upRules, now); limit.Replicas != 40 {
		t.Fatalf("old-event scale-up limit = %d, want 40", limit.Replicas)
	}
}

func TestMinReplicasZeroAllowsScalingToZero(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 10,
		Behavior: &Behavior{
			ScaleDown: ScalingRules{
				Policies: []ScalingPolicy{{Type: PercentPolicy, Value: 100, PeriodSeconds: 60}},
			},
		},
	})

	pods, metric := podsMetricFor(1, 0)
	d := mustDecide(t, engine, testNow, 1, pods, metric)
	if d.DesiredReplicas != 0 {
		t.Fatalf("desired = %d, want 0", d.DesiredReplicas)
	}
	if d.DesiredReplicas < 0 {
		t.Fatalf("desired = %d, must never be negative", d.DesiredReplicas)
	}
}

func TestMinReplicasZeroAllowsScaleFromZero(t *testing.T) {
	tests := []struct {
		name  string
		rules ScalingRules
		want  int32
	}{
		{
			name: "percent",
			rules: ScalingRules{
				SelectPolicy: SelectMax,
				Policies:     []ScalingPolicy{{Type: PercentPolicy, Value: 100, PeriodSeconds: 15}},
			},
			want: 1,
		},
		{
			name: "pods",
			rules: ScalingRules{
				SelectPolicy: SelectMax,
				Policies:     []ScalingPolicy{{Type: PodsPolicy, Value: 3, PeriodSeconds: 15}},
			},
			want: 3,
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			engine := newTestEngine(t, Config{
				MinReplicas: 0,
				MaxReplicas: 10,
				Behavior:    &Behavior{ScaleUp: tc.rules},
			})
			d := mustDecide(t, engine, testNow, 0, nil, objectAverageFor(5))
			if d.MetricDesiredReplicas != 5 {
				t.Fatalf("metric desired = %d, want 5", d.MetricDesiredReplicas)
			}
			if d.DesiredReplicas != tc.want {
				t.Fatalf("desired = %d, want %d", d.DesiredReplicas, tc.want)
			}
		})
	}
}

func TestFinalClampToBounds(t *testing.T) {
	t.Run("max", func(t *testing.T) {
		engine := newTestEngine(t, Config{
			MinReplicas: 0,
			MaxReplicas: 20,
			Behavior:    &Behavior{},
		})
		pods, metric := podsMetricFor(10, 100)
		if d := mustDecide(t, engine, testNow, 10, pods, metric); d.DesiredReplicas != 20 {
			t.Fatalf("desired = %d, want 20", d.DesiredReplicas)
		}
	})
	t.Run("min", func(t *testing.T) {
		engine := newTestEngine(t, Config{
			MinReplicas: 3,
			MaxReplicas: 20,
			Behavior:    &Behavior{},
		})
		pods, metric := podsMetricFor(10, 0)
		if d := mustDecide(t, engine, testNow, 10, pods, metric); d.DesiredReplicas != 3 {
			t.Fatalf("desired = %d, want 3", d.DesiredReplicas)
		}
	})
}

func TestDefaultBehaviorIsKubernetesLike(t *testing.T) {
	engine, err := NewEngine(Config{MinReplicas: 1, MaxReplicas: 20})
	if err != nil {
		t.Fatalf("NewEngine() error = %v", err)
	}

	// Default scale-up: 4 pods per 15s vs 100% per 15s, Max => 5.
	pods, metric := podsMetricFor(1, 10)
	d := mustDecide(t, engine, testNow, 1, pods, metric)
	if d.DesiredReplicas != 5 {
		t.Fatalf("default scale-up desired = %d, want 5", d.DesiredReplicas)
	}

	// Default scale-down stabilization is 300s: after a recommendation of 3,
	// a recommendation of 1 only ten seconds later is held at 3.
	pods, metric = podsMetricFor(10, 3)
	d = mustDecide(t, engine, testNow.Add(time.Minute), 10, pods, metric)
	if d.DesiredReplicas != 3 {
		t.Fatalf("default first down desired = %d, want 3", d.DesiredReplicas)
	}
	pods, metric = podsMetricFor(3, 1)
	d = mustDecide(t, engine, testNow.Add(time.Minute+10*time.Second), 3, pods, metric)
	if d.DesiredReplicas != 3 {
		t.Fatalf("default stabilized down desired = %d, want 3", d.DesiredReplicas)
	}
}

func TestInitialEventsSeedRollingQuota(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{
				Policies: []ScalingPolicy{{Type: PercentPolicy, Value: 100, PeriodSeconds: 60}},
			},
		},
		InitialEvents: []ScaleEvent{
			{Time: testNow.Add(-5 * time.Second), FromReplicas: 10, ToReplicas: 15},
		},
	})

	pods, metric := podsMetricFor(15, 30)
	d := mustDecide(t, engine, testNow, 15, pods, metric)
	// Period-start is 15-5=10, so 100% permits 20, not 30.
	if d.DesiredReplicas != 20 {
		t.Fatalf("desired = %d, want 20", d.DesiredReplicas)
	}
}

func TestConfigBehaviorIsDetached(t *testing.T) {
	cfg := Config{
		MinReplicas: 0,
		MaxReplicas: 10,
		Behavior: &Behavior{
			ScaleUp: ScalingRules{
				Policies: []ScalingPolicy{{Type: PodsPolicy, Value: 4, PeriodSeconds: 15}},
			},
		},
	}
	engine, err := NewEngine(cfg)
	if err != nil {
		t.Fatalf("NewEngine() error = %v", err)
	}

	cfg.Behavior.ScaleUp.Policies[0].Value = 99
	if got := engine.Config().Behavior.ScaleUp.Policies[0].Value; got != 4 {
		t.Fatalf("engine behavior mutated through input config: %d", got)
	}

	snapshot := engine.Config()
	snapshot.Behavior.ScaleUp.Policies[0].Value = 77
	if got := engine.Config().Behavior.ScaleUp.Policies[0].Value; got != 4 {
		t.Fatalf("engine behavior mutated through Config(): %d", got)
	}
}

func TestEventLedgerRecordsOnlyActualChanges(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 100,
		Behavior:    &Behavior{},
	})

	pods, metric := podsMetricFor(10, 10)
	mustDecide(t, engine, testNow, 10, pods, metric)
	if got := len(engine.Events()); got != 0 {
		t.Fatalf("events after no-op = %d, want 0", got)
	}

	pods, metric = podsMetricFor(10, 4)
	mustDecide(t, engine, testNow.Add(time.Second), 10, pods, metric)
	if got := len(engine.Events()); got != 1 {
		t.Fatalf("events after scale = %d, want 1", got)
	}

	pods, metric = podsMetricFor(4, 4)
	mustDecide(t, engine, testNow.Add(2*time.Second), 4, pods, metric)
	if got := len(engine.Events()); got != 1 {
		t.Fatalf("events after no-op = %d, want 1", got)
	}

	events := engine.Events()
	events[0].ToReplicas = 999
	if got := engine.Events()[0].ToReplicas; got != 4 {
		t.Fatalf("Events() did not return a copy: ToReplicas = %d", got)
	}
}

func TestRecordEventAndReset(t *testing.T) {
	engine := newTestEngine(t, Config{
		MinReplicas: 0,
		MaxReplicas: 10,
		Behavior:    &Behavior{},
	})
	if err := engine.RecordEvent(ScaleEvent{Time: testNow, FromReplicas: 1, ToReplicas: 2}); err != nil {
		t.Fatalf("RecordEvent() error = %v", err)
	}
	if err := engine.RecordEvent(ScaleEvent{Time: testNow, FromReplicas: -1, ToReplicas: 2}); !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("RecordEvent(negative) error = %v, want ErrInvalidConfig", err)
	}
	if got := len(engine.Events()); got != 1 {
		t.Fatalf("events = %d, want 1", got)
	}
	engine.Reset()
	if got := len(engine.Events()); got != 0 {
		t.Fatalf("events after reset = %d, want 0", got)
	}
	if got := len(engine.ScaleUpRecommendations()) + len(engine.ScaleDownRecommendations()); got != 0 {
		t.Fatalf("histories after reset = %d, want 0", got)
	}
}

func TestConfigValidation(t *testing.T) {
	tests := []struct {
		name string
		cfg  Config
	}{
		{"negative min", Config{MinReplicas: -1, MaxReplicas: 5}},
		{"zero max", Config{MinReplicas: 0, MaxReplicas: 0}},
		{"max below min", Config{MinReplicas: 5, MaxReplicas: 2}},
		{
			"zero policy period",
			Config{MinReplicas: 0, MaxReplicas: 5, Behavior: &Behavior{
				ScaleUp: ScalingRules{Policies: []ScalingPolicy{{Type: PodsPolicy, Value: 1}}},
			}},
		},
		{
			"bad select policy",
			Config{MinReplicas: 0, MaxReplicas: 5, Behavior: &Behavior{
				ScaleUp: ScalingRules{SelectPolicy: SelectPolicy("Sometimes")},
			}},
		},
		{
			"negative window",
			Config{MinReplicas: 0, MaxReplicas: 5, Behavior: &Behavior{
				ScaleDown: ScalingRules{StabilizationWindowSeconds: -1},
			}},
		},
		{
			"bad policy type",
			Config{MinReplicas: 0, MaxReplicas: 5, Behavior: &Behavior{
				ScaleUp: ScalingRules{Policies: []ScalingPolicy{{Type: PolicyType("Pods!"), Value: 1, PeriodSeconds: 5}}},
			}},
		},
		{
			"negative initial event",
			Config{MinReplicas: 0, MaxReplicas: 5, InitialEvents: []ScaleEvent{
				{FromReplicas: -1, ToReplicas: 2},
			}},
		},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			if _, err := NewEngine(tc.cfg); !errors.Is(err, ErrInvalidConfig) {
				t.Fatalf("NewEngine() error = %v, want ErrInvalidConfig", err)
			}
		})
	}
}

func TestNegativeCurrentReplicasRejected(t *testing.T) {
	engine := newTestEngine(t, Config{MinReplicas: 0, MaxReplicas: 5, Behavior: &Behavior{}})
	_, err := engine.Decide(Request{Now: testNow, CurrentReplicas: -1})
	if !errors.Is(err, ErrInvalidConfig) {
		t.Fatalf("Decide() error = %v, want ErrInvalidConfig", err)
	}
}
