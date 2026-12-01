package gcra_test

import (
	"testing"
	"time"

	"prescreen.local/ps-ea634371eb/gcra"
)

func TestClusterFallbackConfigAggregatesToCentralRate(t *testing.T) {
	central := gcra.MustConfigFromBurstTokens(10*time.Millisecond, 5)
	const nodeCount = 8

	fallback, err := gcra.ClusterFallbackConfig(central, nodeCount, 1)
	if err != nil {
		t.Fatal(err)
	}
	if want := 80 * time.Millisecond; fallback.EmissionInterval != want {
		t.Fatalf("fallback interval = %s, want %s", fallback.EmissionInterval, want)
	}
	if fallback.DelayVariationTolerance != 0 || fallback.BurstCapacity() != 1 {
		t.Fatalf("strict fallback config = %+v burst=%d", fallback, fallback.BurstCapacity())
	}

	burstFallback, err := gcra.ClusterFallbackConfig(central, nodeCount, 3)
	if err != nil {
		t.Fatal(err)
	}
	if wantTolerance := 160 * time.Millisecond; burstFallback.DelayVariationTolerance != wantTolerance {
		t.Fatalf("fallback tolerance = %s, want %s", burstFallback.DelayVariationTolerance, wantTolerance)
	}
	if burstFallback.BurstCapacity() != 3 {
		t.Fatalf("fallback burst = %d, want 3", burstFallback.BurstCapacity())
	}

	if _, err := gcra.ClusterFallbackConfig(central, 0, 1); err == nil {
		t.Fatal("expected error for zero node count")
	}
}
