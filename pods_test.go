package hpa

import (
	"testing"
	"time"
)

func readyPod(name string, usage float64) PodMetric {
	return PodMetric{Name: name, Ready: true, HasMetric: true, Usage: usage}
}

func TestMissingPodFallbackIsAsymmetric(t *testing.T) {
	now := time.Unix(100, 0)

	t.Run("scale up assumes zero percent", func(t *testing.T) {
		pods := []PodMetric{
			readyPod("ready-1", 300),
			readyPod("ready-2", 300),
			readyPod("ready-3", 300),
			readyPod("ready-4", 300),
			{Name: "missing", Ready: true, HasMetric: false},
		}
		result, err := CalculatePodRatio(now, 5, 100, pods, PodRatioConfig{})
		if err != nil {
			t.Fatalf("CalculatePodRatio: %v", err)
		}
		if result.InitialUsageRatio != 3.0 {
			t.Fatalf("initial ratio = %v, want 3.0", result.InitialUsageRatio)
		}
		if result.UsageRatio != 2.4 {
			t.Fatalf("effective ratio = %v, want 2.4", result.UsageRatio)
		}
		if result.MissingFallback != "0%" {
			t.Fatalf("fallback = %q, want 0%%", result.MissingFallback)
		}
		if result.DesiredReplicas != 12 {
			t.Fatalf("desired = %d, want 12", result.DesiredReplicas)
		}
	})

	t.Run("scale down assumes one hundred percent", func(t *testing.T) {
		pods := []PodMetric{
			readyPod("ready-1", 20),
			readyPod("ready-2", 20),
			readyPod("ready-3", 20),
			readyPod("ready-4", 20),
			{Name: "missing", Ready: true, HasMetric: false},
		}
		result, err := CalculatePodRatio(now, 5, 100, pods, PodRatioConfig{})
		if err != nil {
			t.Fatalf("CalculatePodRatio: %v", err)
		}
		if result.InitialUsageRatio != 0.2 {
			t.Fatalf("initial ratio = %v, want 0.2", result.InitialUsageRatio)
		}
		if result.UsageRatio != 0.36 {
			t.Fatalf("effective ratio = %v, want 0.36", result.UsageRatio)
		}
		if result.MissingFallback != "100%" {
			t.Fatalf("fallback = %q, want 100%%", result.MissingFallback)
		}
		if result.DesiredReplicas != 2 {
			t.Fatalf("desired = %d, want 2", result.DesiredReplicas)
		}
	})

	t.Run("all missing keeps current replicas", func(t *testing.T) {
		pods := []PodMetric{
			{Name: "missing-1", Ready: true},
			{Name: "missing-2", Ready: true},
		}
		result, err := CalculatePodRatio(now, 3, 100, pods, PodRatioConfig{})
		if err != nil {
			t.Fatalf("CalculatePodRatio: %v", err)
		}
		if result.DesiredReplicas != 3 {
			t.Fatalf("desired = %d, want conservative current value 3", result.DesiredReplicas)
		}
		if result.ClassName != "no-data" {
			t.Fatalf("class = %q, want no-data", result.ClassName)
		}
	})
}

func TestUnreadyAndIgnoredPods(t *testing.T) {
	now := time.Unix(1000, 0)
	pods := []PodMetric{
		readyPod("ready-1", 20),
		readyPod("ready-2", 20),
		readyPod("ready-3", 20),
		readyPod("ready-4", 20),
		{Name: "unready", Ready: false, HasMetric: true, Usage: 1000},
	}

	result, err := CalculatePodRatio(now, 5, 100, pods, PodRatioConfig{})
	if err != nil {
		t.Fatalf("CalculatePodRatio: %v", err)
	}
	if result.Count(PodUnready) != 1 {
		t.Fatalf("unready count = %d, want 1", result.Count(PodUnready))
	}
	if !result.ScaleUpWithUnready {
		t.Fatalf("expected unready pod to enter the scale-up-with-unready path")
	}
	if result.DesiredReplicas != 5 {
		t.Fatalf("desired = %d, want current value 5; unready pod must not force downscale", result.DesiredReplicas)
	}
	if result.UsageRatio != 0.16 {
		t.Fatalf("effective ratio = %v, want 0.16 after unready usage is zeroed", result.UsageRatio)
	}

	upPods := []PodMetric{
		readyPod("ready-1", 300),
		readyPod("ready-2", 300),
		readyPod("ready-3", 300),
		readyPod("ready-4", 300),
		{Name: "unready", Ready: false, HasMetric: true, Usage: 1_000},
	}
	up, err := CalculatePodRatio(now, 5, 100, upPods, PodRatioConfig{})
	if err != nil {
		t.Fatalf("CalculatePodRatio scale up with unready: %v", err)
	}
	if !up.ScaleUpWithUnready {
		t.Fatalf("expected scale-up-with-unready path")
	}
	if up.UsageRatio != 2.4 {
		t.Fatalf("effective ratio = %v, want 2.4 with unready usage zeroed", up.UsageRatio)
	}
	if up.DesiredReplicas != 12 {
		t.Fatalf("desired = %d, want 12", up.DesiredReplicas)
	}

	started := now.Add(-time.Minute)
	ignoredPods := []PodMetric{
		readyPod("ready-1", 300),
		readyPod("ready-2", 300),
		readyPod("ready-3", 300),
		readyPod("ready-4", 300),
		{Name: "starting", Ready: false, StartTime: started, HasMetric: true, Usage: 1000},
	}
	ignored, err := CalculatePodRatio(now, 5, 100, ignoredPods, PodRatioConfig{
		CPUInitializationPeriod: 5 * time.Minute,
	})
	if err != nil {
		t.Fatalf("CalculatePodRatio with startup grace: %v", err)
	}
	if ignored.Count(PodIgnored) != 1 {
		t.Fatalf("ignored count = %d, want 1", ignored.Count(PodIgnored))
	}
	if ignored.InitialUsageRatio != 3.0 {
		t.Fatalf("ignored initial ratio = %v, want 3.0", ignored.InitialUsageRatio)
	}
	if ignored.DesiredReplicas != 12 {
		t.Fatalf("desired = %d, want 12", ignored.DesiredReplicas)
	}
}

func TestToleranceDeadBandIsInclusive(t *testing.T) {
	now := time.Unix(200, 0)

	tests := []struct {
		name       string
		usage      float64
		current    int32
		want       int32
		wantWithin bool
	}{
		{name: "up boundary inclusive", usage: 110, current: 10, want: 10, wantWithin: true},
		{name: "up beyond boundary", usage: 111, current: 10, want: 12},
		{name: "down boundary inclusive", usage: 90, current: 10, want: 10, wantWithin: true},
		{name: "down beyond boundary", usage: 89, current: 10, want: 9},
	}

	for _, test := range tests {
		t.Run(test.name, func(t *testing.T) {
			pods := make([]PodMetric, test.current)
			for i := range pods {
				pods[i] = readyPod("pod", test.usage)
			}
			result, err := CalculatePodRatio(now, test.current, 100, pods, PodRatioConfig{})
			if err != nil {
				t.Fatalf("CalculatePodRatio: %v", err)
			}
			if result.DesiredReplicas != test.want {
				t.Fatalf("desired = %d, want %d", result.DesiredReplicas, test.want)
			}
			if result.WithinTolerance != test.wantWithin {
				t.Fatalf("withinTolerance = %v, want %v", result.WithinTolerance, test.wantWithin)
			}
		})
	}
}

func TestPodSpecificTargetAndMissingFallback(t *testing.T) {
	now := time.Unix(300, 0)
	pods := []PodMetric{
		{Name: "ready", Ready: true, HasMetric: true, Usage: 0, TargetUsage: 50},
		{Name: "missing", Ready: true, TargetUsage: 50},
	}
	result, err := CalculatePodRatio(now, 2, 100, pods, PodRatioConfig{})
	if err != nil {
		t.Fatalf("CalculatePodRatio: %v", err)
	}
	if result.InitialUsageRatio != 0.0 {
		t.Fatalf("initial ratio = %v, want 0.0", result.InitialUsageRatio)
	}
	if result.UsageRatio != 0.5 {
		t.Fatalf("effective ratio = %v, want 0.5", result.UsageRatio)
	}
	if result.MissingFallback != "100%" {
		t.Fatalf("fallback = %q, want 100%%", result.MissingFallback)
	}
	if result.DesiredReplicas != 1 {
		t.Fatalf("desired = %d, want 1", result.DesiredReplicas)
	}
}
