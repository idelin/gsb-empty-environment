package hpa

import (
	"testing"
	"time"
)

func unrestrictedConfig(min, max int32) AutoscalerConfig {
	return AutoscalerConfig{
		MinReplicas:                   min,
		MaxReplicas:                   max,
		DisableScaleDownStabilization: true,
		ScaleUpRules: ScalingRules{
			Policies: []ScalingPolicy{{Type: PodsPolicy, Value: 1_000, PeriodSeconds: 60}},
		},
		ScaleDownRules: ScalingRules{
			Policies: []ScalingPolicy{{Type: PercentPolicy, Value: 100, PeriodSeconds: 60}},
		},
	}
}

func TestAutoscalerTakesMaximumMetricProposal(t *testing.T) {
	autoscaler, err := NewAutoscaler(unrestrictedConfig(1, 20))
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	now := time.Unix(100_000, 0)
	pods := make([]PodMetric, 5)
	for i := range pods {
		pods[i] = readyPod("pod", 50)
	}
	decision, err := autoscaler.Reconcile(now, 5, []MetricObservation{
		{Name: "cpu", Type: ResourceMetric, TargetValue: 100, Pods: pods},
		{Name: "external", Type: ExternalMetric, CurrentValue: 200, TargetValue: 100},
	})
	if err != nil {
		t.Fatalf("Reconcile: %v", err)
	}
	if len(decision.Proposals) != 2 {
		t.Fatalf("proposal count = %d, want 2", len(decision.Proposals))
	}
	if decision.Proposals[0].DesiredReplicas != 3 {
		t.Fatalf("resource proposal = %d, want 3", decision.Proposals[0].DesiredReplicas)
	}
	if decision.Proposals[1].DesiredReplicas != 10 {
		t.Fatalf("external proposal = %d, want 10", decision.Proposals[1].DesiredReplicas)
	}
	if decision.FinalReplicas != 10 {
		t.Fatalf("final replicas = %d, want 10", decision.FinalReplicas)
	}
}

func TestAutoscalerClampsToConfiguredBounds(t *testing.T) {
	now := time.Unix(110_000, 0)
	pods := make([]PodMetric, 10)
	for i := range pods {
		pods[i] = readyPod("pod", 200)
	}

	autoscaler, err := NewAutoscaler(unrestrictedConfig(1, 12))
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	decision, err := autoscaler.Reconcile(now, 10, []MetricObservation{
		{Name: "cpu", TargetValue: 100, Pods: pods},
	})
	if err != nil {
		t.Fatalf("Reconcile: %v", err)
	}
	if decision.RawRecommendation != 20 {
		t.Fatalf("raw = %d, want 20", decision.RawRecommendation)
	}
	if decision.FinalReplicas != 12 {
		t.Fatalf("final = %d, want max clamp 12", decision.FinalReplicas)
	}
	if decision.LimitedBy != "maxReplicas" {
		t.Fatalf("limitedBy = %q, want maxReplicas", decision.LimitedBy)
	}

	lowPods := make([]PodMetric, 2)
	for i := range lowPods {
		lowPods[i] = readyPod("pod", 0)
	}
	autoscaler, err = NewAutoscaler(unrestrictedConfig(3, 12))
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	decision, err = autoscaler.Reconcile(now, 2, []MetricObservation{
		{Name: "cpu", TargetValue: 100, Pods: lowPods},
	})
	if err != nil {
		t.Fatalf("Reconcile: %v", err)
	}
	if decision.RawRecommendation != 0 {
		t.Fatalf("raw = %d, want 0", decision.RawRecommendation)
	}
	if decision.FinalReplicas != 3 {
		t.Fatalf("final = %d, want min clamp 3", decision.FinalReplicas)
	}
	if decision.LimitedBy != "minReplicas" {
		t.Fatalf("limitedBy = %q, want minReplicas", decision.LimitedBy)
	}
}

func TestAutoscalerSupportsScaleToZeroAndWakeToOne(t *testing.T) {
	now := time.Unix(120_000, 0)

	autoscaler, err := NewAutoscaler(unrestrictedConfig(0, 10))
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	zeroPods := []PodMetric{
		readyPod("pod-1", 0),
		readyPod("pod-2", 0),
	}
	decision, err := autoscaler.Reconcile(now, 2, []MetricObservation{
		{Name: "cpu", TargetValue: 100, Pods: zeroPods},
	})
	if err != nil {
		t.Fatalf("Reconcile scale to zero: %v", err)
	}
	if decision.FinalReplicas != 0 {
		t.Fatalf("final = %d, want 0", decision.FinalReplicas)
	}

	wakeConfig := unrestrictedConfig(0, 10)
	wakeConfig.ScaleUpRules = ScalingRules{
		Policies: []ScalingPolicy{{Type: PercentPolicy, Value: 10, PeriodSeconds: 60}},
	}
	wakeAutoscaler, err := NewAutoscaler(wakeConfig)
	if err != nil {
		t.Fatalf("NewAutoscaler wake: %v", err)
	}
	decision, err = wakeAutoscaler.Reconcile(now, 0, []MetricObservation{
		{Name: "external", Type: ExternalMetric, CurrentValue: 200, TargetValue: 100},
	})
	if err != nil {
		t.Fatalf("Reconcile wake: %v", err)
	}
	if decision.RawRecommendation != 1 {
		t.Fatalf("raw = %d, want 1", decision.RawRecommendation)
	}
	if decision.FinalReplicas != 1 {
		t.Fatalf("final = %d, want 1 even with a zero-baseline Percent policy", decision.FinalReplicas)
	}
}

func TestAutoscalerDefaultScaleDownStabilization(t *testing.T) {
	config := unrestrictedConfig(1, 20)
	config.DisableScaleDownStabilization = false
	config.ScaleDownStabilizationWindow = 0
	autoscaler, err := NewAutoscaler(config)
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	_, down := autoscaler.Stabilizer().Windows()
	if down != DefaultScaleDownStabilizationWindow {
		t.Fatalf("scale-down window = %v, want %v", down, DefaultScaleDownStabilizationWindow)
	}

	now := time.Unix(130_000, 0)
	highPods := make([]PodMetric, 10)
	for i := range highPods {
		highPods[i] = readyPod("pod", 100)
	}
	decision, err := autoscaler.Reconcile(now, 10, []MetricObservation{
		{Name: "cpu", TargetValue: 100, Pods: highPods},
	})
	if err != nil {
		t.Fatalf("Reconcile high: %v", err)
	}
	if decision.RawRecommendation != 10 {
		t.Fatalf("high raw = %d, want 10", decision.RawRecommendation)
	}

	lowPods := make([]PodMetric, 10)
	for i := range lowPods {
		lowPods[i] = readyPod("pod", 10)
	}
	decision, err = autoscaler.Reconcile(now.Add(time.Minute), 10, []MetricObservation{
		{Name: "cpu", TargetValue: 100, Pods: lowPods},
	})
	if err != nil {
		t.Fatalf("Reconcile low: %v", err)
	}
	if decision.RawRecommendation != 1 {
		t.Fatalf("low raw = %d, want 1", decision.RawRecommendation)
	}
	if decision.FinalReplicas != 10 {
		t.Fatalf("final = %d, want 300s stabilization to hold 10", decision.FinalReplicas)
	}
	if decision.LimitedBy != "stabilization" {
		t.Fatalf("limitedBy = %q, want stabilization", decision.LimitedBy)
	}
}

func TestMetricWithoutDataPreventsDownscale(t *testing.T) {
	config := unrestrictedConfig(0, 10)
	autoscaler, err := NewAutoscaler(config)
	if err != nil {
		t.Fatalf("NewAutoscaler: %v", err)
	}
	now := time.Unix(140_000, 0)
	missingPods := []PodMetric{
		{Name: "missing-1", Ready: true},
		{Name: "missing-2", Ready: true},
	}
	decision, err := autoscaler.Reconcile(now, 5, []MetricObservation{
		{Name: "missing", TargetValue: 100, Pods: missingPods},
		{Name: "idle", Type: ExternalMetric, CurrentValue: 10, TargetValue: 100},
	})
	if err != nil {
		t.Fatalf("Reconcile: %v", err)
	}
	if !decision.Proposals[0].NoData {
		t.Fatalf("missing proposal was not marked NoData")
	}
	if decision.Proposals[1].DesiredReplicas != 1 {
		t.Fatalf("idle proposal = %d, want 1", decision.Proposals[1].DesiredReplicas)
	}
	if decision.FinalReplicas != 5 {
		t.Fatalf("final = %d, want 5; a missing metric must block downscale", decision.FinalReplicas)
	}
}

func TestClampReplicas(t *testing.T) {
	tests := []struct {
		name     string
		replicas int32
		min      int32
		max      int32
		want     int32
	}{
		{name: "below minimum", replicas: 1, min: 3, max: 10, want: 3},
		{name: "above maximum", replicas: 12, min: 1, max: 10, want: 10},
		{name: "inside range", replicas: 5, min: 3, max: 10, want: 5},
		{name: "zero replica minimum", replicas: 0, min: 0, max: 10, want: 0},
	}
	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			if got := ClampReplicas(test.replicas, test.min, test.max); got != test.want {
				t.Fatalf("ClampReplicas() = %d, want %d", got, test.want)
			}
		})
	}
}
