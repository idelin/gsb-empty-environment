package hpa

import (
	"math"
	"testing"
	"time"
)

func TestDefaultOptionsAndConfig(t *testing.T) {
	opts := DefaultOptions()
	if opts.Tolerance != DefaultTolerance {
		t.Fatalf("tolerance = %v, want %v", opts.Tolerance, DefaultTolerance)
	}
	if opts.CPUInitializationPeriod != 5*time.Minute {
		t.Fatalf("cpu initialization period = %v, want 5m", opts.CPUInitializationPeriod)
	}
	if opts.InitialReadinessDelay != 30*time.Second {
		t.Fatalf("initial readiness delay = %v, want 30s", opts.InitialReadinessDelay)
	}

	cfg := DefaultConfig(0, 5)
	if cfg.MinReplicas != 0 || cfg.MaxReplicas != 5 {
		t.Fatalf("bounds = [%d,%d], want [0,5]", cfg.MinReplicas, cfg.MaxReplicas)
	}
	if cfg.Tolerance != DefaultTolerance {
		t.Fatalf("config tolerance = %v, want %v", cfg.Tolerance, DefaultTolerance)
	}
}

func TestScaleEventDeltaAndDirectionString(t *testing.T) {
	if got := (ScaleEvent{FromReplicas: 10, ToReplicas: 15}).Delta(); got != 5 {
		t.Fatalf("up delta = %d, want 5", got)
	}
	if got := (ScaleEvent{FromReplicas: 15, ToReplicas: 10}).Delta(); got != -5 {
		t.Fatalf("down delta = %d, want -5", got)
	}
	if DirectionUp.String() != "up" || DirectionDown.String() != "down" || DirectionNone.String() != "none" {
		t.Fatalf("unexpected direction strings: %q %q %q",
			DirectionUp.String(), DirectionDown.String(), DirectionNone.String())
	}
}

func TestSaturationHelpers(t *testing.T) {
	if got := ceilToInt32(math.Inf(1)); got != math.MaxInt32 {
		t.Fatalf("ceil(inf) = %d, want MaxInt32", got)
	}
	if got := ceilToInt32(math.NaN()); got != 0 {
		t.Fatalf("ceil(NaN) = %d, want 0", got)
	}
	if got := floorToInt32(math.Inf(1)); got != math.MaxInt32 {
		t.Fatalf("floor(inf) = %d, want MaxInt32", got)
	}
	if got := floorToInt32(-1); got != 0 {
		t.Fatalf("floor(-1) = %d, want 0", got)
	}
	if got := addSaturated(math.MaxInt32-1, 10); got != math.MaxInt32 {
		t.Fatalf("addSaturated overflow = %d, want MaxInt32", got)
	}
	if got := addSaturated(5, 0); got != 5 {
		t.Fatalf("addSaturated zero = %d, want 5", got)
	}
}

func TestScaleLimitsWithoutPolicies(t *testing.T) {
	up := ScaleUpLimit(10, nil, ScalingRules{}, testNow)
	if !up.Enabled || up.HasLimit {
		t.Fatalf("up limit = %+v, want enabled without limit", up)
	}

	down := ScaleDownLimit(10, nil, ScalingRules{}, testNow)
	if !down.Enabled || down.HasLimit {
		t.Fatalf("down limit = %+v, want enabled without limit", down)
	}

	disabled := ScaleUpLimit(10, nil, ScalingRules{SelectPolicy: SelectDisabled}, testNow)
	if disabled.Enabled {
		t.Fatalf("disabled up limit = %+v, want disabled", disabled)
	}
}
