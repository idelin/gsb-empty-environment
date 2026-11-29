package hpa

import (
	"math"
	"testing"
	"time"
)

var testStart = time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC)

func testEngine(t *testing.T, config Config) *Engine {
	t.Helper()
	engine, err := NewEngine(config)
	if err != nil {
		t.Fatalf("NewEngine() error = %v", err)
	}
	return engine
}

func readyPods(count int, usage, request float64) []PodState {
	pods := make([]PodState, 0, count)
	for i := 0; i < count; i++ {
		pods = append(pods, PodState{
			Name:      "ready-" + string(rune('a'+i)),
			Phase:     PhaseRunning,
			Ready:     true,
			StartTime: testStart.Add(-time.Hour),
			Usage:     map[string]float64{"cpu": usage},
			Requests:  map[string]float64{"cpu": request},
		})
	}
	return pods
}

func mixedReadyPods(ready, unready int, readyUsage, unreadyUsage, request float64) []PodState {
	pods := readyPods(ready, readyUsage, request)
	for i := 0; i < unready; i++ {
		pods = append(pods, PodState{
			Name:      "unready-" + string(rune('a'+i)),
			Phase:     PhaseRunning,
			Ready:     false,
			StartTime: testStart.Add(-time.Hour),
			Usage:     map[string]float64{"cpu": unreadyUsage},
			Requests:  map[string]float64{"cpu": request},
		})
	}
	return pods
}

func cpuReading(target float64) MetricReading {
	return MetricReading{Spec: ResourceUtilization("cpu", target)}
}

func TestToleranceDeadZoneAndDefault(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})

	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 52, 100),
		Metrics:         []MetricReading{cpuReading(50)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if !decision.Metrics[0].WithinTolerance {
		t.Fatalf("ratio %v should be inside the default 0.1 tolerance", decision.Metrics[0].UsageRatio)
	}
	if decision.DesiredReplicas != 4 {
		t.Fatalf("DesiredReplicas = %d, want 4", decision.DesiredReplicas)
	}

	engine = testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	decision, err = engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 56, 100),
		Metrics:         []MetricReading{cpuReading(50)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.DesiredReplicas != 5 {
		t.Fatalf("DesiredReplicas = %d, want 5", decision.DesiredReplicas)
	}
}

func TestMetricArbitrationUsesMaximum(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 30})
	pods := readyPods(4, 20, 100)
	for i := range pods {
		pods[i].Usage["rps"] = 50
	}

	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            pods,
		Metrics: []MetricReading{
			cpuReading(100),
			{Spec: PodsAverage("rps", 100)},
			{Spec: ExternalValue("queue_depth", 10), Values: []float64{70}},
		},
		Now: testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.RawRecommendation != 7 {
		t.Fatalf("RawRecommendation = %d, want 7", decision.RawRecommendation)
	}
	if decision.DesiredReplicas != 7 {
		t.Fatalf("DesiredReplicas = %d, want 7", decision.DesiredReplicas)
	}
}

func TestResourceAverageAndPodsAverage(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	pods := readyPods(2, 0, 0)
	pods[0].Usage["memory"] = 60
	pods[1].Usage["memory"] = 80

	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 2,
		Pods:            pods,
		Metrics:         []MetricReading{{Spec: ResourceAverage("memory", 70)}},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.DesiredReplicas != 2 {
		t.Fatalf("Resource average DesiredReplicas = %d, want 2", decision.DesiredReplicas)
	}

	engine = testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	pods = readyPods(2, 0, 0)
	pods[0].Usage["rps"] = 100
	pods[1].Usage["rps"] = 300
	decision, err = engine.Reconcile(Input{
		CurrentReplicas: 2,
		Pods:            pods,
		Metrics:         []MetricReading{{Spec: PodsAverage("rps", 100)}},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.DesiredReplicas != 4 {
		t.Fatalf("Pods average DesiredReplicas = %d, want 4", decision.DesiredReplicas)
	}
}

func TestExternalValueAndAverage(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	pods := readyPods(4, 0, 0)

	valueDecision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            pods,
		Metrics: []MetricReading{{
			Spec:   ExternalValue("work", 10),
			Values: []float64{80, 20},
		}},
		Now: testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if valueDecision.DesiredReplicas != 10 {
		t.Fatalf("External Value DesiredReplicas = %d, want 10", valueDecision.DesiredReplicas)
	}

	engine = testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	averageDecision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            pods,
		Metrics: []MetricReading{{
			Spec:   ExternalAverage("work", 10),
			Values: []float64{80},
		}},
		Now: testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if averageDecision.DesiredReplicas != 8 {
		t.Fatalf("External Average DesiredReplicas = %d, want 8", averageDecision.DesiredReplicas)
	}
}

func TestUnreadyPodsDoNotCausePrematureScaleUp(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            mixedReadyPods(2, 2, 200, 0, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.Metrics[0].ReadyPods != 2 || decision.Metrics[0].UnreadyPods != 2 {
		t.Fatalf("readiness counts = ready %d, unready %d; want 2, 2",
			decision.Metrics[0].ReadyPods, decision.Metrics[0].UnreadyPods)
	}
	if decision.DesiredReplicas != 4 {
		t.Fatalf("DesiredReplicas = %d, want 4 (no scale-up from cold pods)", decision.DesiredReplicas)
	}
}

func TestUnreadyPodsAreCountedOnScaleDown(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            mixedReadyPods(2, 2, 25, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.DesiredReplicas != 3 {
		t.Fatalf("DesiredReplicas = %d, want 3; unready pods must prevent over-shrinking", decision.DesiredReplicas)
	}
}

func TestInitializationAndStaleMetricsAreSetAside(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas:             1,
		MaxReplicas:             20,
		CPUInitializationPeriod: 5 * time.Minute,
		InitialReadinessDelay:   30 * time.Second,
	})
	pods := readyPods(2, 200, 100)
	pods = append(pods,
		PodState{
			Name:      "initializing",
			Phase:     PhaseRunning,
			Ready:     false,
			StartTime: testStart.Add(-10 * time.Second),
			Usage:     map[string]float64{"cpu": 0},
			Requests:  map[string]float64{"cpu": 100},
		},
		PodState{
			Name:       "stale",
			Phase:      PhaseRunning,
			Ready:      true,
			StartTime:  testStart.Add(-time.Hour),
			ReadyTime:  testStart.Add(-2 * time.Minute),
			Usage:      map[string]float64{"cpu": 0},
			Requests:   map[string]float64{"cpu": 100},
			MetricTime: map[string]time.Time{"cpu": testStart.Add(-3 * time.Minute)},
		},
	)

	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            pods,
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if decision.Metrics[0].InitializingPods != 1 || decision.Metrics[0].UnreadyPods != 1 {
		t.Fatalf("set-aside counts = initializing %d, unready %d; want 1, 1",
			decision.Metrics[0].InitializingPods, decision.Metrics[0].UnreadyPods)
	}
	if decision.DesiredReplicas != 4 {
		t.Fatalf("DesiredReplicas = %d, want 4", decision.DesiredReplicas)
	}
}

func TestScaleUpStabilizationUsesMinimumRecentRecommendation(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas: 1,
		MaxReplicas: 100,
		ScaleUp:     ScalingRules{StabilizationWindow: 300 * time.Second},
	})

	first, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("first Reconcile() error = %v", err)
	}
	if first.DesiredReplicas != 8 {
		t.Fatalf("first DesiredReplicas = %d, want 8", first.DesiredReplicas)
	}

	second, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(10 * time.Second),
	})
	if err != nil {
		t.Fatalf("second Reconcile() error = %v", err)
	}
	if second.RawRecommendation != 16 || second.StabilizedRecommendation != 8 {
		t.Fatalf("second recommendations = raw %d, stabilized %d; want 16, 8",
			second.RawRecommendation, second.StabilizedRecommendation)
	}
	if second.DesiredReplicas != 8 {
		t.Fatalf("second DesiredReplicas = %d, want 8", second.DesiredReplicas)
	}

	expired, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 150, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(301 * time.Second),
	})
	if err != nil {
		t.Fatalf("expired Reconcile() error = %v", err)
	}
	if expired.StabilizedRecommendation != 12 {
		t.Fatalf("StabilizedRecommendation = %d, want 12 after history expiry", expired.StabilizedRecommendation)
	}
}

func TestScaleDownStabilizationUsesMaximumRecentRecommendation(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas: 1,
		MaxReplicas: 100,
		ScaleDown: ScalingRules{
			StabilizationWindowSeconds: Seconds(300),
		},
	})

	first, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("first Reconcile() error = %v", err)
	}
	if first.DesiredReplicas != 2 {
		t.Fatalf("first DesiredReplicas = %d, want 2", first.DesiredReplicas)
	}

	second, err := engine.Reconcile(Input{
		CurrentReplicas: 2,
		Pods:            readyPods(2, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(10 * time.Second),
	})
	if err != nil {
		t.Fatalf("second Reconcile() error = %v", err)
	}
	if second.RawRecommendation != 1 || second.StabilizedRecommendation != 2 {
		t.Fatalf("second recommendations = raw %d, stabilized %d; want 1, 2",
			second.RawRecommendation, second.StabilizedRecommendation)
	}
	if second.DesiredReplicas != 2 {
		t.Fatalf("second DesiredReplicas = %d, want 2", second.DesiredReplicas)
	}

	expired, err := engine.Reconcile(Input{
		CurrentReplicas: 2,
		Pods:            readyPods(2, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(301 * time.Second),
	})
	if err != nil {
		t.Fatalf("expired Reconcile() error = %v", err)
	}
	if expired.StabilizedRecommendation != 1 {
		t.Fatalf("StabilizedRecommendation = %d, want 1 after history expiry", expired.StabilizedRecommendation)
	}
}

func TestDefaultStabilizationWindows(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 100})

	up, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("scale-up Reconcile() error = %v", err)
	}
	if up.DesiredReplicas != 16 {
		t.Fatalf("scale-up DesiredReplicas = %d, want 16 with the default zero window", up.DesiredReplicas)
	}

	down, err := engine.Reconcile(Input{
		CurrentReplicas: 16,
		Pods:            readyPods(16, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(time.Second),
	})
	if err != nil {
		t.Fatalf("scale-down Reconcile() error = %v", err)
	}
	if down.DesiredReplicas != 4 {
		t.Fatalf("scale-down DesiredReplicas = %d, want 4", down.DesiredReplicas)
	}

	held, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 25, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(2 * time.Second),
	})
	if err != nil {
		t.Fatalf("held Reconcile() error = %v", err)
	}
	if held.DesiredReplicas != 4 {
		t.Fatalf("held DesiredReplicas = %d, want 4 under the default 300s scale-down window", held.DesiredReplicas)
	}
}

func TestDisabledScaleDownAndAllowedScaleUp(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas: 1,
		MaxReplicas: 20,
		ScaleDown:   ScalingRules{SelectPolicy: SelectDisabled},
	})
	down, err := engine.Reconcile(Input{
		CurrentReplicas: 5,
		Pods:            readyPods(5, 20, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("scale-down Reconcile() error = %v", err)
	}
	if down.DesiredReplicas != 5 || down.Direction != ScaleNone {
		t.Fatalf("disabled scale-down = desired %d, direction %s; want 5, None", down.DesiredReplicas, down.Direction)
	}

	up, err := engine.Reconcile(Input{
		CurrentReplicas: 5,
		Pods:            readyPods(5, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(time.Second),
	})
	if err != nil {
		t.Fatalf("scale-up Reconcile() error = %v", err)
	}
	if up.DesiredReplicas != 10 {
		t.Fatalf("scale-up DesiredReplicas = %d, want 10", up.DesiredReplicas)
	}
}

func TestRatePoliciesSelectMaxAndMin(t *testing.T) {
	policies := []ScalingPolicy{
		{Type: PodsPolicy, Value: 2, PeriodSeconds: 60},
		{Type: PercentPolicy, Value: 100, PeriodSeconds: 60},
	}

	maxResult, err := ApplyScalingPolicies(4, 10, policies, SelectMax, nil, testStart)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies(Max) error = %v", err)
	}
	if maxResult != 8 {
		t.Fatalf("Max result = %d, want 8", maxResult)
	}

	minResult, err := ApplyScalingPolicies(4, 10, policies, SelectMin, nil, testStart)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies(Min) error = %v", err)
	}
	if minResult != 6 {
		t.Fatalf("Min result = %d, want 6", minResult)
	}
}

func TestPercentPolicyRoundsUpAndSlidingWindow(t *testing.T) {
	percentResult, err := ApplyScalingPolicies(
		3,
		10,
		[]ScalingPolicy{{Type: PercentPolicy, Value: 50, PeriodSeconds: 60}},
		SelectMax,
		nil,
		testStart,
	)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies() error = %v", err)
	}
	if percentResult != 5 {
		t.Fatalf("Percent result = %d, want 5 (ceil(3 * 50%%))", percentResult)
	}

	events := []ScaleEvent{{
		At:        testStart.Add(-10 * time.Second),
		Direction: ScaleUp,
		Delta:     2,
		From:      4,
		To:        6,
	}}
	limited, err := ApplyScalingPolicies(
		6,
		10,
		[]ScalingPolicy{{Type: PodsPolicy, Value: 2, PeriodSeconds: 60}},
		SelectMax,
		events,
		testStart,
	)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies() error = %v", err)
	}
	if limited != 6 {
		t.Fatalf("limited result = %d, want 6 while prior change is in window", limited)
	}

	limited, err = ApplyScalingPolicies(
		6,
		10,
		[]ScalingPolicy{{Type: PodsPolicy, Value: 2, PeriodSeconds: 60}},
		SelectMax,
		events,
		testStart.Add(50*time.Second),
	)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies() error = %v", err)
	}
	if limited != 8 {
		t.Fatalf("limited result = %d, want 8 after event expiry", limited)
	}
}

func TestEngineRateLimitHistory(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas: 1,
		MaxReplicas: 20,
		ScaleUp: ScalingRules{
			Policies: []ScalingPolicy{{Type: PodsPolicy, Value: 2, PeriodSeconds: 60}},
		},
	})

	first, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("first Reconcile() error = %v", err)
	}
	if first.DesiredReplicas != 6 {
		t.Fatalf("first DesiredReplicas = %d, want 6", first.DesiredReplicas)
	}

	second, err := engine.Reconcile(Input{
		CurrentReplicas: 6,
		Pods:            readyPods(6, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(time.Second),
	})
	if err != nil {
		t.Fatalf("second Reconcile() error = %v", err)
	}
	if second.DesiredReplicas != 6 {
		t.Fatalf("second DesiredReplicas = %d, want 6; rate window is exhausted", second.DesiredReplicas)
	}

	third, err := engine.Reconcile(Input{
		CurrentReplicas: 6,
		Pods:            readyPods(6, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(61 * time.Second),
	})
	if err != nil {
		t.Fatalf("third Reconcile() error = %v", err)
	}
	if third.DesiredReplicas != 8 {
		t.Fatalf("third DesiredReplicas = %d, want 8 after the period expired", third.DesiredReplicas)
	}
}

func TestScaleDownRateLimitHistory(t *testing.T) {
	engine := testEngine(t, Config{
		MinReplicas: 1,
		MaxReplicas: 20,
		ScaleDown: ScalingRules{
			StabilizationWindowSeconds: Seconds(0),
			Policies:                   []ScalingPolicy{{Type: PercentPolicy, Value: 20, PeriodSeconds: 60}},
		},
	})

	first, err := engine.Reconcile(Input{
		CurrentReplicas: 10,
		Pods:            readyPods(10, 10, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("first Reconcile() error = %v", err)
	}
	if first.DesiredReplicas != 8 {
		t.Fatalf("first DesiredReplicas = %d, want 8", first.DesiredReplicas)
	}

	second, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 10, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(time.Second),
	})
	if err != nil {
		t.Fatalf("second Reconcile() error = %v", err)
	}
	if second.DesiredReplicas != 8 {
		t.Fatalf("second DesiredReplicas = %d, want 8 while the downscale event is in window", second.DesiredReplicas)
	}

	third, err := engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 10, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart.Add(61 * time.Second),
	})
	if err != nil {
		t.Fatalf("third Reconcile() error = %v", err)
	}
	if third.DesiredReplicas != 6 {
		t.Fatalf("third DesiredReplicas = %d, want 6 after the period expired", third.DesiredReplicas)
	}
}

func TestPolicySelectorsOnScaleDown(t *testing.T) {
	policies := []ScalingPolicy{
		{Type: PodsPolicy, Value: 2, PeriodSeconds: 60},
		{Type: PercentPolicy, Value: 50, PeriodSeconds: 60},
	}

	maxResult, err := ApplyScalingPolicies(10, 1, policies, SelectMax, nil, testStart)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies(Max) error = %v", err)
	}
	if maxResult != 5 {
		t.Fatalf("Max scale-down result = %d, want 5", maxResult)
	}

	minResult, err := ApplyScalingPolicies(10, 1, policies, SelectMin, nil, testStart)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies(Min) error = %v", err)
	}
	if minResult != 8 {
		t.Fatalf("Min scale-down result = %d, want 8", minResult)
	}

	disabledResult, err := ApplyScalingPolicies(10, 1, policies, SelectDisabled, nil, testStart)
	if err != nil {
		t.Fatalf("ApplyScalingPolicies(Disabled) error = %v", err)
	}
	if disabledResult != 10 {
		t.Fatalf("Disabled scale-down result = %d, want 10", disabledResult)
	}
}

func TestMissingMetricPreventsScaleDown(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 20})
	pods := readyPods(4, 0, 100)
	for i := range pods {
		delete(pods[i].Usage, "cpu")
	}
	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            pods,
		Metrics: []MetricReading{
			cpuReading(100),
			{Spec: ExternalValue("queue", 100), Values: []float64{10}},
		},
		Now: testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if !decision.MissingMetrics {
		t.Fatal("MissingMetrics = false, want true")
	}
	if decision.DesiredReplicas != 4 {
		t.Fatalf("DesiredReplicas = %d, want 4 when a metric is missing", decision.DesiredReplicas)
	}
}

func TestMinMaxClamping(t *testing.T) {
	engine := testEngine(t, Config{MinReplicas: 1, MaxReplicas: 5})
	up, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 300, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if up.DesiredReplicas != 5 {
		t.Fatalf("max-clamped DesiredReplicas = %d, want 5", up.DesiredReplicas)
	}

	engine = testEngine(t, Config{MinReplicas: 3, MaxReplicas: 20})
	down, err := engine.Reconcile(Input{
		CurrentReplicas: 5,
		Pods:            readyPods(5, 0, 100),
		Metrics:         []MetricReading{cpuReading(100)},
		Now:             testStart,
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if down.DesiredReplicas != 3 {
		t.Fatalf("min-clamped DesiredReplicas = %d, want 3", down.DesiredReplicas)
	}
}

func TestVirtualClock(t *testing.T) {
	clock := NewVirtualClock(testStart)
	engine, err := NewEngine(Config{MinReplicas: 1, MaxReplicas: 20}, WithClock(clock))
	if err != nil {
		t.Fatalf("NewEngine() error = %v", err)
	}

	decision, err := engine.Reconcile(Input{
		CurrentReplicas: 4,
		Pods:            readyPods(4, 200, 100),
		Metrics:         []MetricReading{cpuReading(100)},
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if !decision.Now.Equal(testStart) {
		t.Fatalf("decision time = %v, want %v", decision.Now, testStart)
	}

	clock.Advance(15 * time.Second)
	decision, err = engine.Reconcile(Input{
		CurrentReplicas: 8,
		Pods:            readyPods(8, 100, 100),
		Metrics:         []MetricReading{cpuReading(100)},
	})
	if err != nil {
		t.Fatalf("Reconcile() error = %v", err)
	}
	if !decision.Now.Equal(testStart.Add(15 * time.Second)) {
		t.Fatalf("decision time = %v, want %v", decision.Now, testStart.Add(15*time.Second))
	}
}

func TestValidation(t *testing.T) {
	if _, err := NewEngine(Config{MaxReplicas: 0}); err == nil {
		t.Fatal("NewEngine() accepted zero MaxReplicas")
	}
	if _, err := NewEngine(Config{MinReplicas: 5, MaxReplicas: 2}); err == nil {
		t.Fatal("NewEngine() accepted MaxReplicas below MinReplicas")
	}

	tests := []MetricSpec{
		{Name: "pods", Type: MetricPods, Target: Target{Type: UtilizationTarget, Value: 10}},
		{Name: "external", Type: MetricExternal, Target: Target{Type: UtilizationTarget, Value: 10}},
		{Name: "cpu", Type: MetricResource, Target: Target{Type: UtilizationTarget, Value: 0}},
	}
	for _, spec := range tests {
		if _, err := CalculateMetricReplicas(
			MetricReading{Spec: spec},
			nil,
			1,
			MetricOptions{},
		); err == nil {
			t.Fatalf("CalculateMetricReplicas() accepted invalid spec %+v", spec)
		}
	}
}

func TestCeilReplicasDoesNotOverflow(t *testing.T) {
	if got := ceilReplicas(math.Inf(1)); got != math.MaxInt32 {
		t.Fatalf("ceilReplicas(+Inf) = %d, want %d", got, int32(math.MaxInt32))
	}
	if got := ceilReplicas(math.NaN()); got != 0 {
		t.Fatalf("ceilReplicas(NaN) = %d, want 0", got)
	}
}
