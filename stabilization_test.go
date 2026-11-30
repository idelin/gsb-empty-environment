package hpa

import (
	"testing"
	"time"
)

func TestDefaultScaleDownStabilizationWindow(t *testing.T) {
	stabilizer := NewDefaultStabilizer()
	up, down := stabilizer.Windows()
	if up != 0 {
		t.Fatalf("scale-up window = %v, want 0", up)
	}
	if down != DefaultScaleDownStabilizationWindow {
		t.Fatalf("scale-down window = %v, want %v", down, DefaultScaleDownStabilizationWindow)
	}

	now := time.Unix(10_000, 0)
	if got := stabilizer.Stabilize(now, 10, 10); got != 10 {
		t.Fatalf("initial recommendation = %d, want 10", got)
	}
	if got := stabilizer.Stabilize(now.Add(60*time.Second), 10, 5); got != 10 {
		t.Fatalf("recommendation inside 300s window = %d, want 10", got)
	}
	if got := stabilizer.Stabilize(now.Add(250*time.Second), 10, 5); got != 10 {
		t.Fatalf("recommendation at 250s = %d, want 10", got)
	}
	if got := stabilizer.Stabilize(now.Add(301*time.Second), 10, 5); got != 5 {
		t.Fatalf("recommendation after old high sample expired = %d, want 5", got)
	}

	history := stabilizer.Recommendations()
	for _, recommendation := range history {
		if recommendation.At.Equal(now) {
			t.Fatalf("expired initial high recommendation was not pruned: %+v", history)
		}
	}
}

func TestScaleUpStabilizationUsesMinimumRecommendation(t *testing.T) {
	stabilizer := NewStabilizer(120*time.Second, 0)
	now := time.Unix(20_000, 0)

	if got := stabilizer.Stabilize(now, 5, 10); got != 10 {
		t.Fatalf("first recommendation = %d, want 10", got)
	}
	if got := stabilizer.Stabilize(now.Add(30*time.Second), 5, 20); got != 10 {
		t.Fatalf("scale-up inside window = %d, want minimum 10", got)
	}
	if got := stabilizer.Stabilize(now.Add(151*time.Second), 5, 20); got != 20 {
		t.Fatalf("scale-up after minimum expired = %d, want 20", got)
	}
}

func TestStabilizationNeverReversesDirection(t *testing.T) {
	stabilizer := NewStabilizer(300*time.Second, 300*time.Second)
	now := time.Unix(30_000, 0)

	stabilizer.Stabilize(now, 10, 3)
	if got := stabilizer.Stabilize(now.Add(time.Second), 10, 20); got != 10 {
		t.Fatalf("scale-up with low history = %d, want direction-safe 10", got)
	}

	stabilizer.Stabilize(now.Add(2*time.Second), 10, 30)
	if got := stabilizer.Stabilize(now.Add(3*time.Second), 10, 4); got != 10 {
		t.Fatalf("scale-down with high history = %d, want direction-safe 10", got)
	}
}
