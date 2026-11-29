package promql

import (
	"math"
	"testing"
	"time"
)

func promqlTestAlmostEqual(a, b float64) bool {
	if math.IsNaN(a) && math.IsNaN(b) {
		return true
	}
	diff := math.Abs(a - b)
	scale := math.Max(1, math.Max(math.Abs(a), math.Abs(b)))
	return diff <= 1e-12*scale
}

func TestRateAndIncreaseMultipleCounterResets(t *testing.T) {
	// Raw difference: 25-100 = -75. Resets at 150->20 and 40->5 add
	// 150 and 40, producing a corrected increase of 115.
	samples := []SamplePoint{
		{T: 10_000, V: 100},
		{T: 20_000, V: 150},
		{T: 30_000, V: 20},
		{T: 40_000, V: 40},
		{T: 50_000, V: 5},
		{T: 60_000, V: 25},
	}

	increase, ok := Increase(samples, 0, 60_000)
	if !ok {
		t.Fatal("increase() produced no sample")
	}
	// sampled=50s, avg=10s, first gap=10s, last gap=0.
	// factor=(50+10)/50=1.2, increase=115*1.2=138.
	if !promqlTestAlmostEqual(increase, 138) {
		t.Fatalf("increase = %v, want 138", increase)
	}

	rate, ok := Rate(samples, 0, 60_000)
	if !ok {
		t.Fatal("rate() produced no sample")
	}
	if !promqlTestAlmostEqual(rate, 2.3) {
		t.Fatalf("rate = %v, want 2.3", rate)
	}
}

func TestCounterZeroPointTruncatesLeftExtrapolation(t *testing.T) {
	// sampled=10s, avg=10s, left gap=10s, right gap=30s.
	// The right gap is >= 1.1*avg, so it contributes avg/2=5s.
	// The counter's zero point is 10*(1/100)=0.1s, which truncates the left
	// gap from 10s to 0.1s.
	samples := []SamplePoint{
		{T: 10_000, V: 1},
		{T: 20_000, V: 101},
	}
	increase, ok := Increase(samples, 0, 50_000)
	if !ok {
		t.Fatal("increase() produced no sample")
	}
	if !promqlTestAlmostEqual(increase, 151) {
		t.Fatalf("increase = %v, want 151", increase)
	}
	rate, ok := Rate(samples, 0, 50_000)
	if !ok {
		t.Fatal("rate() produced no sample")
	}
	if !promqlTestAlmostEqual(rate, 3.02) {
		t.Fatalf("rate = %v, want 3.02", rate)
	}
}

func TestExtrapolationThresholdUsesHalfAverageInterval(t *testing.T) {
	// sampled=10s, avg=10s, left gap=50s >= 11s -> 5s.
	// The zero point is 10*(60/100)=6s, which is not shorter than 5s, so the
	// left extrapolation remains 5s. This validates Prometheus' threshold-first
	// ordering.
	samples := []SamplePoint{
		{T: 50_000, V: 60},
		{T: 60_000, V: 160},
	}
	increase, ok := Increase(samples, 0, 60_000)
	if !ok {
		t.Fatal("increase() produced no sample")
	}
	if !promqlTestAlmostEqual(increase, 150) {
		t.Fatalf("increase = %v, want 150", increase)
	}
	rate, ok := Rate(samples, 0, 60_000)
	if !ok {
		t.Fatal("rate() produced no sample")
	}
	if !promqlTestAlmostEqual(rate, 2.5) {
		t.Fatalf("rate = %v, want 2.5", rate)
	}
}

func TestRateAndIncreaseRequireTwoSamples(t *testing.T) {
	stale := StaleNaNValue()
	samples := []SamplePoint{
		{T: 10_000, V: 100},
		{T: 20_000, V: stale},
	}
	if _, ok := Rate(samples, 0, 30_000); ok {
		t.Fatal("rate() emitted with fewer than two non-stale samples")
	}
	if _, ok := Increase(samples, 0, 30_000); ok {
		t.Fatal("increase() emitted with fewer than two non-stale samples")
	}
	if _, ok := IRate(samples, 0, 30_000); ok {
		t.Fatal("irate() emitted with fewer than two non-stale samples")
	}
}

func TestRateSkipsStalenessMarkers(t *testing.T) {
	stale := StaleNaNValue()
	samples := []SamplePoint{
		{T: 10_000, V: 100},
		{T: 20_000, V: 150},
		{T: 30_000, V: stale},
		{T: 40_000, V: 200},
		{T: 50_000, V: 250},
	}
	rate, ok := Rate(samples, 0, 50_000)
	if !ok {
		t.Fatal("rate() produced no sample")
	}
	// Four non-stale samples: sampled=40s, avg=40/3s, left gap=10s,
	// right gap=0. factor=(40+10)/40=1.25; increase=150*1.25=187.5;
	// rate=187.5/50=3.75.
	if !promqlTestAlmostEqual(rate, 3.75) {
		t.Fatalf("rate = %v, want 3.75", rate)
	}
}

func TestDeltaExtrapolatesWithoutCounterResetCorrection(t *testing.T) {
	samples := []SamplePoint{
		{T: 10_000, V: 100},
		{T: 20_000, V: 50},
	}
	delta, ok := Delta(samples, 0, 20_000)
	if !ok {
		t.Fatal("delta() produced no sample")
	}
	// sampled=10s, left gap=10s, right gap=0, factor=2.
	if !promqlTestAlmostEqual(delta, -100) {
		t.Fatalf("delta = %v, want -100", delta)
	}
}

func TestIRateUsesLastTwoSamplesAndHandlesReset(t *testing.T) {
	samples := []SamplePoint{
		{T: 10_000, V: 100},
		{T: 20_000, V: 150},
		{T: 30_000, V: 20},
		{T: 40_000, V: 40},
	}
	rate, ok := IRate(samples, 10_000, 40_000)
	if !ok {
		t.Fatal("irate() produced no sample")
	}
	// The left-open range excludes the 10s sample. The last two are 20 at 30s
	// and 40 at 40s. A reset means (40-20) is replaced by the new value 20,
	// then divided by the 10s interval.
	if !promqlTestAlmostEqual(rate, 2) {
		t.Fatalf("irate = %v, want 2", rate)
	}

	delta, ok := IDelta(samples, 10_000, 40_000)
	if !ok {
		t.Fatal("idelta() produced no sample")
	}
	if !promqlTestAlmostEqual(delta, 20) {
		t.Fatalf("idelta = %v, want 20", delta)
	}
}

func TestRateVectorOmitsShortSeries(t *testing.T) {
	set := Matrix{
		{
			Labels:  Labels{MetricName: "requests_total", "job": "good"},
			Samples: []SamplePoint{{T: 10_000, V: 10}, {T: 20_000, V: 20}},
		},
		{
			Labels:  Labels{MetricName: "requests_total", "job": "short"},
			Samples: []SamplePoint{{T: 20_000, V: 20}},
		},
	}
	got := RateVector(set, 20_000, 20*time.Second)
	if len(got) != 1 || got[0].Label("job") != "good" {
		t.Fatalf("rate vector = %v, want only the good series", got)
	}
	if !promqlTestAlmostEqual(got[0].V, 1) {
		t.Fatalf("rate = %v, want 1", got[0].V)
	}
}
