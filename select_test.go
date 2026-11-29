package promql

import (
	"math"
	"testing"
	"time"
)

func TestIsStaleNaNExactBitPattern(t *testing.T) {
	stale := StaleNaNValue()
	if !IsStaleNaN(stale) {
		t.Fatal("staleness marker was not recognized")
	}
	if IsStaleNaN(math.NaN()) {
		t.Fatal("ordinary NaN must not be treated as a staleness marker")
	}
	if IsStaleNaN(math.Float64frombits(0xfff0000000000002)) {
		t.Fatal("negative NaN with a different bit pattern must not be stale")
	}
	if got := math.Float64bits(stale); got != StalenessNaNPattern {
		t.Fatalf("staleness bits = %#x, want %#x", got, StalenessNaNPattern)
	}
}

func TestSelectInstantVectorStalenessBlocksLookback(t *testing.T) {
	stale := StaleNaNValue()
	series := Matrix{{
		Labels: Labels{MetricName: "requests_total", "job": "api"},
		Samples: []SamplePoint{
			{T: 0, V: 1},
			{T: 60_000, V: 2},
			{T: 120_000, V: stale},
		},
	}}

	if got := SelectInstantVector(series, 130_000, 5*time.Minute); len(got) != 0 {
		t.Fatalf("latest stale sample must suppress the series, got %v", got)
	}
	if got := SelectInstantVector(series, 115_000, 5*time.Minute); len(got) != 1 || got[0].V != 2 {
		t.Fatalf("before the stale marker, got %v, want value 2", got)
	}

	// A normal NaN is a value, not a deletion marker.
	series[0].Samples[2].V = math.NaN()
	got := SelectInstantVector(series, 130_000, 5*time.Minute)
	if len(got) != 1 {
		t.Fatalf("normal NaN sample should be retained, got %v", got)
	}
	if !math.IsNaN(got[0].V) {
		t.Fatalf("normal NaN changed to %v", got[0].V)
	}
}

func TestLookbackWindowIsLeftOpen(t *testing.T) {
	series := Matrix{{
		Labels:  Labels{MetricName: "up", "instance": "a"},
		Samples: []SamplePoint{{T: 60_000, V: 1}},
	}}
	if got := SelectInstantVector(series, 120_000, time.Minute); len(got) != 0 {
		t.Fatalf("sample exactly at t-lookback must be excluded, got %v", got)
	}
	series[0].Samples[0].T = 60_001
	if got := SelectInstantVector(series, 120_000, time.Minute); len(got) != 1 {
		t.Fatalf("sample inside (t-lookback, t] must be selected, got %v", got)
	}
}

func TestSelectRangeVectorDropsStalePoints(t *testing.T) {
	stale := StaleNaNValue()
	series := Matrix{
		{
			Labels: Labels{MetricName: "up", "instance": "a"},
			Samples: []SamplePoint{
				{T: 10_000, V: 1},
				{T: 20_000, V: stale},
				{T: 30_000, V: 3},
			},
		},
		{
			Labels:  Labels{MetricName: "up", "instance": "b"},
			Samples: []SamplePoint{{T: 20_000, V: stale}},
		},
	}

	got := SelectRangeVector(series, 30_000, 30*time.Second)
	if len(got) != 1 {
		t.Fatalf("got %d series, want 1", len(got))
	}
	if len(got[0].Samples) != 2 || got[0].Samples[0].V != 1 || got[0].Samples[1].V != 3 {
		t.Fatalf("range samples = %v, want values [1 3]", got[0].Samples)
	}
}
