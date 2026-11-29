package exponentialhistogram

import (
	"math"
	"testing"
)

func assertInvariant(t *testing.T, histogram *Histogram) {
	t.Helper()
	positive := histogram.PositiveBuckets()
	negative := histogram.NegativeBuckets()
	if positive.Len() > histogram.MaxSize() {
		t.Fatalf("positive span %d exceeds MaxSize %d", positive.Len(), histogram.MaxSize())
	}
	if negative.Len() > histogram.MaxSize() {
		t.Fatalf("negative span %d exceeds MaxSize %d", negative.Len(), histogram.MaxSize())
	}
	total := histogram.ZeroCount() + positive.Total() + negative.Total()
	if total != histogram.Count() {
		t.Fatalf("bucket total %d != count %d", total, histogram.Count())
	}
	if histogram.Count() == 0 {
		return
	}
	minimum, ok := histogram.Min()
	if !ok {
		t.Fatal("non-empty histogram has no minimum")
	}
	maximum, ok := histogram.Max()
	if !ok {
		t.Fatal("non-empty histogram has no maximum")
	}
	if minimum > maximum {
		t.Fatalf("minimum %g exceeds maximum %g", minimum, maximum)
	}
}

func TestRecordThreeRangesZeroThresholdAndInvalidValues(t *testing.T) {
	histogram, err := New(WithZeroThreshold(0.5))
	if err != nil {
		t.Fatal(err)
	}
	values := []float64{-10, -1, -0.5, 0, 0.5, 0.6, 10}
	for _, value := range values {
		if err := histogram.Record(value); err != nil {
			t.Fatalf("Record(%g): %v", value, err)
		}
	}

	before := histogram.Snapshot()
	if err := histogram.Record(math.NaN()); err != ErrNonFinite {
		t.Fatalf("Record(NaN) error = %v, want ErrNonFinite", err)
	}
	if err := histogram.Record(math.Inf(1)); err != ErrNonFinite {
		t.Fatalf("Record(+Inf) error = %v, want ErrNonFinite", err)
	}
	after := histogram.Snapshot()
	if before.Count != after.Count || before.Sum != after.Sum || before.ZeroCount != after.ZeroCount {
		t.Fatal("non-finite values changed histogram state")
	}

	if got := histogram.Count(); got != 7 {
		t.Fatalf("Count() = %d, want 7", got)
	}
	if got := histogram.ZeroCount(); got != 3 {
		t.Fatalf("ZeroCount() = %d, want 3", got)
	}
	if got := histogram.PositiveBuckets().Total(); got != 2 {
		t.Fatalf("positive count = %d, want 2", got)
	}
	if got := histogram.NegativeBuckets().Total(); got != 2 {
		t.Fatalf("negative count = %d, want 2", got)
	}
	if got := histogram.Sum(); math.Abs(got-(-0.4)) > 1e-12 {
		t.Fatalf("Sum() = %g, want -0.4", got)
	}
	if minimum, _ := histogram.Min(); minimum != -10 {
		t.Fatalf("Min() = %g, want -10", minimum)
	}
	if maximum, _ := histogram.Max(); maximum != 10 {
		t.Fatalf("Max() = %g, want 10", maximum)
	}
	assertInvariant(t, histogram)
}

func TestAutomaticDownsamplingAcrossTenOrdersOfMagnitude(t *testing.T) {
	histogram, err := New(
		WithMaxSize(32),
		WithMaxScale(20),
		WithMinScale(-10),
	)
	if err != nil {
		t.Fatal(err)
	}

	const samples = 401
	var expectedSum float64
	var expectedMin = math.Inf(1)
	var expectedMax = math.Inf(-1)
	for i := 0; i < samples; i++ {
		exponent := -5 + 10*float64(i)/float64(samples-1)
		value := math.Pow(10, exponent)
		if i%2 == 0 {
			value = -value
		}
		if err := histogram.Record(value); err != nil {
			t.Fatalf("Record(%g): %v", value, err)
		}
		expectedSum += value
		expectedMin = math.Min(expectedMin, value)
		expectedMax = math.Max(expectedMax, value)
	}

	if histogram.Scale() >= DefaultMaxScale-1 {
		t.Fatalf("scale did not downsample: got %d", histogram.Scale())
	}
	if histogram.Count() != samples {
		t.Fatalf("Count() = %d, want %d", histogram.Count(), samples)
	}
	if math.Abs(histogram.Sum()-expectedSum) > math.Abs(expectedSum)*1e-12 {
		t.Fatalf("Sum() = %g, want %g", histogram.Sum(), expectedSum)
	}
	if minimum, _ := histogram.Min(); minimum != expectedMin {
		t.Fatalf("Min() = %g, want %g", minimum, expectedMin)
	}
	if maximum, _ := histogram.Max(); maximum != expectedMax {
		t.Fatalf("Max() = %g, want %g", maximum, expectedMax)
	}
	assertInvariant(t, histogram)
}

func TestDownscaleMergesAdjacentBucketsAndPreservesTotals(t *testing.T) {
	histogram, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{1, 2, 4, 8} {
		if err := histogram.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	before := histogram.Snapshot()
	if err := histogram.Downscale(1); err != nil {
		t.Fatal(err)
	}
	after := histogram.Snapshot()
	if after.Count != before.Count || after.Sum != before.Sum || after.ZeroCount != before.ZeroCount {
		t.Fatal("downscale changed count, sum, or zero count")
	}
	if after.Count != after.Positive.Total()+after.Negative.Total()+after.ZeroCount {
		t.Fatal("downscale changed total bucket population")
	}
	if after.Min != before.Min || after.Max != before.Max {
		t.Fatal("downscale changed minimum or maximum")
	}
	assertInvariant(t, histogram)
}

func TestRingGrowthInBothDirections(t *testing.T) {
	histogram, err := New(WithMaxSize(160), WithMaxScale(4))
	if err != nil {
		t.Fatal(err)
	}
	values := []float64{1e6, 1e-6, 1e3, 1e-3, 1, 1e5, 1e-5, 10}
	for _, value := range values {
		if err := histogram.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	positive := histogram.PositiveBuckets()
	if positive.Len() == 0 {
		t.Fatal("expected populated positive buckets")
	}
	if positive.Offset+positive.Len()-1 < positive.Offset {
		t.Fatal("invalid bucket range")
	}
	if positive.Total() != uint64(len(values)) {
		t.Fatalf("positive total = %d, want %d", positive.Total(), len(values))
	}
	assertInvariant(t, histogram)
}

func TestFullFloatRangeDownsamplesToMaxSize(t *testing.T) {
	histogram, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	values := []float64{
		math.SmallestNonzeroFloat64,
		math.Ldexp(1, -1022),
		1,
		math.Ldexp(1, 1023),
		math.MaxFloat64,
	}
	for _, value := range values {
		if err := histogram.Record(value); err != nil {
			t.Fatalf("Record(%g): %v", value, err)
		}
	}
	if histogram.Scale() > -2 {
		t.Fatalf("scale = %d, expected multi-level reduction", histogram.Scale())
	}
	if histogram.Count() != uint64(len(values)) {
		t.Fatalf("Count() = %d, want %d", histogram.Count(), len(values))
	}
	if minimum, _ := histogram.Min(); minimum != values[0] {
		t.Fatalf("Min() = %g, want %g", minimum, values[0])
	}
	if maximum, _ := histogram.Max(); maximum != values[len(values)-1] {
		t.Fatalf("Max() = %g, want %g", maximum, values[len(values)-1])
	}
	assertInvariant(t, histogram)
}

func TestQuantileBoundsAndPercentileValidation(t *testing.T) {
	histogram, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	if _, ok := histogram.Quantile(0.5); ok {
		t.Fatal("empty histogram returned a quantile")
	}
	for _, value := range []float64{-10, 0, 10} {
		if err := histogram.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	if minimum, ok := histogram.Quantile(0); !ok || minimum != -10 {
		t.Fatalf("Quantile(0) = %g, %v; want -10, true", minimum, ok)
	}
	if maximum, ok := histogram.Quantile(1); !ok || maximum != 10 {
		t.Fatalf("Quantile(1) = %g, %v; want 10, true", maximum, ok)
	}
	if median, ok := histogram.P50(); !ok || median != 0 {
		t.Fatalf("P50() = %g, %v; want 0, true", median, ok)
	}
	for _, percentile := range []float64{-1, 101, math.NaN()} {
		if _, ok := histogram.Percentile(percentile); ok {
			t.Errorf("Percentile(%g) unexpectedly succeeded", percentile)
		}
	}
}

func TestResetRestoresInitialScaleAndEmptyState(t *testing.T) {
	histogram, err := New(WithMaxSize(32), WithMaxScale(12), WithZeroThreshold(0.1))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{-1e9, 0, 1e9} {
		if err := histogram.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	histogram.Reset()
	if histogram.Scale() != 12 || histogram.Count() != 0 || histogram.ZeroCount() != 0 {
		t.Fatalf("Reset left state: scale=%d count=%d zero=%d", histogram.Scale(), histogram.Count(), histogram.ZeroCount())
	}
	if _, ok := histogram.Min(); ok {
		t.Fatal("Reset retained minimum")
	}
	if _, ok := histogram.Quantile(0.5); ok {
		t.Fatal("Reset histogram returned a quantile")
	}
	assertInvariant(t, histogram)
}
