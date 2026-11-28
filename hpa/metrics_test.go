package hpa

import (
	"errors"
	"testing"
	"time"
)

var testNow = time.Date(2026, 11, 29, 12, 0, 0, 0, time.UTC)

func readyPods(names ...string) []Pod {
	pods := make([]Pod, 0, len(names))
	for _, name := range names {
		pods = append(pods, Pod{Name: name, Phase: PodRunning, Ready: true})
	}
	return pods
}

func mustMetric(t *testing.T, current int32, pods []Pod, metric Metric, opts Options) MetricRecommendation {
	t.Helper()
	rec, err := CalculateMetric(current, pods, metric, testNow, opts)
	if err != nil {
		t.Fatalf("CalculateMetric() error = %v", err)
	}
	return rec
}

func TestResourceUtilizationBasic(t *testing.T) {
	pods := readyPods("a", "b", "c")
	opts := Options{Tolerance: 0.1}

	usage := map[string]float64{"a": 100, "b": 100, "c": 100}
	requests := map[string]float64{"a": 100, "b": 100, "c": 100}
	metric := Metric{Spec: ResourceUtilization("cpu", 50), PodValues: usage, Requests: requests}

	rec := mustMetric(t, 3, pods, metric, opts)
	if rec.DesiredReplicas != 6 {
		t.Fatalf("desired = %d, want 6", rec.DesiredReplicas)
	}
	if rec.Ratio != 2 {
		t.Fatalf("ratio = %v, want 2", rec.Ratio)
	}

	// Within the tolerance band: hold.
	for name := range usage {
		usage[name] = 52
	}
	rec = mustMetric(t, 3, pods, metric, opts)
	if rec.DesiredReplicas != 3 || !rec.WithinTolerance {
		t.Fatalf("desired = %d withinTolerance = %v, want 3/true", rec.DesiredReplicas, rec.WithinTolerance)
	}

	// Scale-down: 30% / 50% = 0.6 -> ceil(0.6*3) = 2.
	for name := range usage {
		usage[name] = 30
	}
	rec = mustMetric(t, 3, pods, metric, opts)
	if rec.DesiredReplicas != 2 {
		t.Fatalf("desired = %d, want 2", rec.DesiredReplicas)
	}
}

func TestResourceUtilizationMissingPodsAreAsymmetric(t *testing.T) {
	opts := Options{Tolerance: 0.1}

	// Scale-up direction: two ready pods at 200% of their request, two pods
	// without an observation. Missing pods contribute 0% utilization, so the
	// aggregate is 400/800 = 50%, exactly on target at four replicas.
	upPods := readyPods("a", "b", "c", "d")
	upMetric := Metric{
		Spec: ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{
			"a": 200,
			"b": 200,
		},
		Requests: map[string]float64{
			"a": 200,
			"b": 200,
			"c": 200,
			"d": 200,
		},
	}
	rec := mustMetric(t, 4, upPods, upMetric, opts)
	if rec.DesiredReplicas != 4 {
		t.Fatalf("scale-up desired = %d, want 4 (missing pods must contribute 0%%)", rec.DesiredReplicas)
	}
	if rec.IncludedPods != 2 || rec.MissingPods != 2 {
		t.Fatalf("included/missing = %d/%d, want 2/2", rec.IncludedPods, rec.MissingPods)
	}

	// Scale-down direction: two ready pods at 0%, two pods without an
	// observation. Missing pods contribute their full request (100%
	// utilization), so the aggregate is 200/400 = 50% and the recommendation
	// holds at four instead of collapsing to zero.
	downPods := readyPods("a", "b", "c", "d")
	downMetric := Metric{
		Spec: ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{
			"a": 0,
			"b": 0,
		},
		Requests: map[string]float64{
			"a": 100,
			"b": 100,
			"c": 100,
			"d": 100,
		},
	}
	rec = mustMetric(t, 4, downPods, downMetric, opts)
	if rec.DesiredReplicas != 4 {
		t.Fatalf("scale-down desired = %d, want 4 (missing pods must count as 100%%)", rec.DesiredReplicas)
	}
}

func TestResourceUtilizationMissingPodsWithUnknownRequestUseAverage(t *testing.T) {
	pods := readyPods("a", "b", "c")
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"a": 100, "b": 100},
		Requests:  map[string]float64{"a": 100, "b": 100},
	}
	rec := mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired = %d, want 4", rec.DesiredReplicas)
	}
}

func TestResourceAverageValue(t *testing.T) {
	pods := readyPods("a", "b", "c")
	opts := Options{Tolerance: 0.1}

	metric := Metric{
		Spec:      ResourceAverageValue("memory", 100),
		PodValues: map[string]float64{"a": 100, "b": 100, "c": 100},
	}
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 3 {
		t.Fatalf("on-target desired = %d, want 3", rec.DesiredReplicas)
	}

	metric.PodValues = map[string]float64{"a": 200, "b": 200, "c": 200}
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 6 {
		t.Fatalf("scale-up desired = %d, want 6", rec.DesiredReplicas)
	}

	metric.PodValues = map[string]float64{"a": 50, "b": 50, "c": 50}
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 2 {
		t.Fatalf("scale-down desired = %d, want 2", rec.DesiredReplicas)
	}

	// Two missing pods are assumed to sit at the target, so they each add one
	// replica of demand: (50+50+100+100)/100 = 3.
	pods = readyPods("a", "b", "c", "d")
	metric.PodValues = map[string]float64{"a": 50, "b": 50}
	if rec := mustMetric(t, 4, pods, metric, opts); rec.DesiredReplicas != 3 {
		t.Fatalf("missing-pod desired = %d, want 3", rec.DesiredReplicas)
	}
}

func TestPodsAverageValue(t *testing.T) {
	pods := readyPods("a", "b", "c")
	opts := Options{Tolerance: 0.1}

	metric := Metric{
		Spec:      PodsAverageValue("requests_per_second", 20),
		PodValues: map[string]float64{"a": 10, "b": 20, "c": 30},
	}
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 3 {
		t.Fatalf("on-target desired = %d, want 3", rec.DesiredReplicas)
	}

	metric.Spec = PodsAverageValue("requests_per_second", 10)
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 6 {
		t.Fatalf("scale-up desired = %d, want 6", rec.DesiredReplicas)
	}

	// The third pod has no observation. On the scale-down path it is assumed
	// to be at target: (10+10+20)/20 = 2.
	metric = Metric{
		Spec:      PodsAverageValue("requests_per_second", 20),
		PodValues: map[string]float64{"a": 10, "b": 10},
	}
	if rec := mustMetric(t, 3, pods, metric, opts); rec.DesiredReplicas != 2 {
		t.Fatalf("missing-pod desired = %d, want 2", rec.DesiredReplicas)
	}
}

func TestPodsMetricExcludesUnreadyPods(t *testing.T) {
	pods := []Pod{
		{Name: "a", Phase: PodRunning, Ready: true},
		{Name: "b", Phase: PodRunning, Ready: true},
		{Name: "c", Phase: PodPending, Ready: false},
	}
	metric := Metric{
		Spec:      PodsAverageValue("q", 100),
		PodValues: map[string]float64{"a": 100, "b": 100, "c": 10000},
	}
	rec := mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 3 {
		t.Fatalf("desired = %d, want 3 (unready pod must be excluded)", rec.DesiredReplicas)
	}
	if rec.IncludedPods != 2 || rec.MissingPods != 1 {
		t.Fatalf("included/missing = %d/%d, want 2/1", rec.IncludedPods, rec.MissingPods)
	}
}

func TestObjectAndExternalMetrics(t *testing.T) {
	opts := Options{Tolerance: 0.1}
	pods := readyPods("a", "b", "c", "d")

	tests := []struct {
		name    string
		spec    MetricSpec
		value   float64
		current int32
		want    int32
	}{
		{"object value up", ObjectValue("queue", 20), 100, 4, 20},
		{"object value on target", ObjectValue("queue", 100), 100, 4, 4},
		{"object value slight up", ObjectValue("queue", 100), 120, 4, 5},
		{"object average on target", ObjectAverageValue("queue", 25), 100, 4, 4},
		{"object average up", ObjectAverageValue("queue", 25), 120, 4, 5},
		{"external value up", ExternalValue("queue", 20), 100, 4, 20},
		{"external average up", ExternalAverageValue("queue", 25), 120, 4, 5},
		{"object value from zero", ObjectValue("queue", 20), 100, 0, 1},
		{"object average from zero", ObjectAverageValue("queue", 25), 100, 0, 4},
	}
	for _, tc := range tests {
		t.Run(tc.name, func(t *testing.T) {
			rec := mustMetric(t, tc.current, pods, Metric{Spec: tc.spec, Value: tc.value}, opts)
			if rec.DesiredReplicas != tc.want {
				t.Fatalf("desired = %d, want %d", rec.DesiredReplicas, tc.want)
			}
		})
	}
}

func TestToleranceDeadband(t *testing.T) {
	pods := readyPods("a", "b", "c", "d", "e", "f", "g", "h", "i", "j")

	podsMetric := func(value float64) Metric {
		values := make(map[string]float64, len(pods))
		for _, pod := range pods {
			values[pod.Name] = value
		}
		return Metric{Spec: PodsAverageValue("q", 100), PodValues: values}
	}

	// 90% is exactly on the lower tolerance boundary and must hold.
	if rec := mustMetric(t, 10, pods, podsMetric(90), Options{Tolerance: 0.1}); rec.DesiredReplicas != 10 {
		t.Fatalf("ratio 0.90 desired = %d, want 10", rec.DesiredReplicas)
	}
	// 105% is inside the band.
	if rec := mustMetric(t, 10, pods, podsMetric(105), Options{Tolerance: 0.1}); rec.DesiredReplicas != 10 {
		t.Fatalf("ratio 1.05 desired = %d, want 10", rec.DesiredReplicas)
	}
	// 89% is outside the band.
	if rec := mustMetric(t, 10, pods, podsMetric(89), Options{Tolerance: 0.1}); rec.DesiredReplicas != 9 {
		t.Fatalf("ratio 0.89 desired = %d, want 9", rec.DesiredReplicas)
	}
	// 111% is outside the band.
	if rec := mustMetric(t, 10, pods, podsMetric(111), Options{Tolerance: 0.1}); rec.DesiredReplicas != 12 {
		t.Fatalf("ratio 1.11 desired = %d, want 12", rec.DesiredReplicas)
	}
	// A wider custom band absorbs 115%.
	if rec := mustMetric(t, 10, pods, podsMetric(115), Options{Tolerance: 0.2}); rec.DesiredReplicas != 10 {
		t.Fatalf("ratio 1.15 tolerance 0.2 desired = %d, want 10", rec.DesiredReplicas)
	}
	// A negative tolerance disables the dead band.
	if rec := mustMetric(t, 10, pods, podsMetric(105), Options{Tolerance: -1}); rec.DesiredReplicas != 11 {
		t.Fatalf("ratio 1.05 tolerance disabled desired = %d, want 11", rec.DesiredReplicas)
	}
}

func TestCPUInitializationPeriodIgnoresColdStartSample(t *testing.T) {
	pods := []Pod{
		{Name: "old-a", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "old-b", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "new", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-time.Minute)},
	}
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"old-a": 100, "old-b": 100, "new": 1000},
		Requests:  map[string]float64{"old-a": 100, "old-b": 100, "new": 50},
	}

	rec := mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1, CPUInitializationPeriod: 5 * time.Minute})
	if rec.DesiredReplicas != 5 {
		t.Fatalf("desired with cold-start guard = %d, want 5", rec.DesiredReplicas)
	}
	if rec.MissingPods != 1 {
		t.Fatalf("missing pods = %d, want 1", rec.MissingPods)
	}

	rec = mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 29 {
		t.Fatalf("desired without cold-start guard = %d, want 29", rec.DesiredReplicas)
	}
}

func TestInitialReadinessDelayIgnoresBrandNewMissingPod(t *testing.T) {
	pods := []Pod{
		{Name: "a", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "b", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "new", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Second)},
	}
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"a": 80, "b": 80},
		Requests:  map[string]float64{"a": 100, "b": 100, "new": 1000},
	}

	rec := mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1, InitialReadinessDelay: 30 * time.Second})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired with readiness delay = %d, want 4", rec.DesiredReplicas)
	}
	if rec.IgnoredPods != 1 || rec.MissingPods != 0 {
		t.Fatalf("ignored/missing = %d/%d, want 1/0", rec.IgnoredPods, rec.MissingPods)
	}

	rec = mustMetric(t, 3, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 3 {
		t.Fatalf("desired without readiness delay = %d, want 3", rec.DesiredReplicas)
	}
	if rec.MissingPods != 1 {
		t.Fatalf("missing pods without delay = %d, want 1", rec.MissingPods)
	}
}

func TestInitialReadinessDelayStillGuardsScaleDownBase(t *testing.T) {
	pods := []Pod{
		{Name: "a", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "b", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Minute)},
		{Name: "c", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Second)},
		{Name: "d", Phase: PodRunning, Ready: true, StartTime: testNow.Add(-10 * time.Second)},
	}
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"a": 25, "b": 25},
		Requests:  map[string]float64{"a": 100, "b": 100, "c": 100, "d": 100},
	}

	// The two young pods are ignored for the metric average, but the
	// scale-down base remains the full current replica count, so the
	// recommendation is ceil(0.5*4) = 2 rather than ceil(0.5*2) = 1.
	rec := mustMetric(t, 4, pods, metric, Options{Tolerance: 0.1, InitialReadinessDelay: 30 * time.Second})
	if rec.DesiredReplicas != 2 {
		t.Fatalf("desired with readiness delay = %d, want 2", rec.DesiredReplicas)
	}
	if rec.IgnoredPods != 2 || rec.MissingPods != 0 {
		t.Fatalf("ignored/missing = %d/%d, want 2/0", rec.IgnoredPods, rec.MissingPods)
	}

	// Once their delay has elapsed they are charged 100%, which prevents the
	// scale-down entirely in this scenario.
	rec = mustMetric(t, 4, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired without readiness delay = %d, want 4", rec.DesiredReplicas)
	}
}

func TestDeletingAndFinishedPodsAreIgnored(t *testing.T) {
	deletionTime := testNow.Add(-time.Second)
	base := []Pod{
		{Name: "a", Phase: PodRunning, Ready: true},
		{Name: "b", Phase: PodRunning, Ready: true},
		{Name: "c", Phase: PodRunning, Ready: true, DeletionTimestamp: &deletionTime},
	}
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"a": 100, "b": 100, "c": 10000},
		Requests:  map[string]float64{"a": 100, "b": 100, "c": 100},
	}

	rec := mustMetric(t, 3, base, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired with terminating pod = %d, want 4", rec.DesiredReplicas)
	}

	marked := append([]Pod(nil), base...)
	marked[2].DeletionTimestamp = nil
	marked[2].MarkedForDeletion = true
	rec = mustMetric(t, 3, marked, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired with marked-for-deletion pod = %d, want 4", rec.DesiredReplicas)
	}

	finished := append([]Pod(nil), base...)
	finished[2].DeletionTimestamp = nil
	finished[2].Phase = PodSucceeded
	rec = mustMetric(t, 3, finished, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 4 {
		t.Fatalf("desired with succeeded pod = %d, want 4", rec.DesiredReplicas)
	}
}

func TestTerminatingPodsAreRemovedFromScaleDownBase(t *testing.T) {
	deletionTime := testNow.Add(-time.Second)
	pods := []Pod{
		{Name: "a", Phase: PodRunning, Ready: true},
		{Name: "b", Phase: PodRunning, Ready: true},
		{Name: "c", Phase: PodRunning, Ready: true, DeletionTimestamp: &deletionTime},
		{Name: "d", Phase: PodRunning, Ready: true, DeletionTimestamp: &deletionTime},
	}
	metric := Metric{
		Spec:      ResourceUtilization("cpu", 50),
		PodValues: map[string]float64{"a": 25, "b": 25},
		Requests:  map[string]float64{"a": 100, "b": 100, "c": 100, "d": 100},
	}

	// The two terminating pods are not replicas: the scale-down base is 2, so
	// 0.5*2 = 1 rather than 0.5*4 = 2.
	rec := mustMetric(t, 4, pods, metric, Options{Tolerance: 0.1})
	if rec.DesiredReplicas != 1 {
		t.Fatalf("desired = %d, want 1", rec.DesiredReplicas)
	}
	if rec.IgnoredPods != 2 || rec.MissingPods != 0 {
		t.Fatalf("ignored/missing = %d/%d, want 2/0", rec.IgnoredPods, rec.MissingPods)
	}
}

func TestNoUsableMetricsKeepsCurrentReplicas(t *testing.T) {
	pods := readyPods("a", "b")
	metrics := []Metric{
		{Spec: ResourceUtilization("cpu", 50)},
		{Spec: PodsAverageValue("q", 10)},
	}
	result, err := EstimateMetrics(5, pods, metrics, testNow, Options{Tolerance: 0.1})
	if err != nil {
		t.Fatalf("EstimateMetrics() error = %v", err)
	}
	if result.DesiredReplicas != 5 {
		t.Fatalf("desired = %d, want 5", result.DesiredReplicas)
	}
	if len(result.Recommendations) != 2 {
		t.Fatalf("recommendations = %d, want 2", len(result.Recommendations))
	}
}

func TestEstimateMetricsTakesMaximum(t *testing.T) {
	pods := readyPods("a", "b", "c")
	metrics := []Metric{
		{
			Spec:      ResourceUtilization("cpu", 50),
			PodValues: map[string]float64{"a": 100, "b": 100, "c": 100},
			Requests:  map[string]float64{"a": 100, "b": 100, "c": 100},
		},
		{
			Spec:      PodsAverageValue("q", 100),
			PodValues: map[string]float64{"a": 50, "b": 50, "c": 50},
		},
	}
	result, err := EstimateMetrics(3, pods, metrics, testNow, Options{Tolerance: 0.1})
	if err != nil {
		t.Fatalf("EstimateMetrics() error = %v", err)
	}
	if result.DesiredReplicas != 6 {
		t.Fatalf("desired = %d, want max(6, 2) = 6", result.DesiredReplicas)
	}
}

func TestMetricValidation(t *testing.T) {
	pods := readyPods("a")
	tests := []MetricSpec{
		{Type: ResourceMetric, Name: "cpu", TargetType: ValueTarget, TargetValue: 1},
		{Type: PodsMetric, Name: "q", TargetType: UtilizationTarget, TargetUtilization: 50},
		{Type: ObjectMetric, Name: "q", TargetType: UtilizationTarget, TargetUtilization: 50},
		{Type: MetricType("Bogus"), Name: "q", TargetType: ValueTarget, TargetValue: 1},
	}
	for _, spec := range tests {
		_, err := CalculateMetric(1, pods, Metric{Spec: spec}, testNow, Options{})
		if !errors.Is(err, ErrInvalidMetric) {
			t.Fatalf("spec %+v error = %v, want ErrInvalidMetric", spec, err)
		}
	}
}

func TestRatioDoesNotExplodeOnZeroTarget(t *testing.T) {
	// Validation must reject zero targets rather than producing Inf/NaN.
	_, err := CalculateMetric(1, readyPods("a"), Metric{Spec: ObjectValue("q", 0), Value: 1}, testNow, Options{})
	if !errors.Is(err, ErrInvalidMetric) {
		t.Fatalf("error = %v, want ErrInvalidMetric", err)
	}
}
