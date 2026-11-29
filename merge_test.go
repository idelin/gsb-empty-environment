package exponentialhistogram

import (
	"math"
	"sort"
	"testing"
)

func TestMergeAlignsDifferentScalesAndOffsets(t *testing.T) {
	a, err := New(WithMaxScale(0), WithMaxSize(160))
	if err != nil {
		t.Fatal(err)
	}
	b, err := New(WithMaxScale(1), WithMaxSize(160))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{1.5, 3} {
		if err := a.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	for _, value := range []float64{2, 6} {
		if err := b.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	if a.Scale() != 0 || b.Scale() != 1 {
		t.Fatalf("unexpected initial scales: %d, %d", a.Scale(), b.Scale())
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if a.Scale() != 0 {
		t.Fatalf("merged scale = %d, want 0", a.Scale())
	}
	if a.Count() != 4 {
		t.Fatalf("Count() = %d, want 4", a.Count())
	}
	if math.Abs(a.Sum()-12.5) > 1e-12 {
		t.Fatalf("Sum() = %g, want 12.5", a.Sum())
	}
	buckets := a.PositiveBuckets()
	want := []uint64{2, 1, 1}
	if buckets.Offset != 0 || len(buckets.Counts) != len(want) {
		t.Fatalf("buckets = %+v, want offset 0 and counts %v", buckets, want)
	}
	for i := range want {
		if buckets.Counts[i] != want[i] {
			t.Fatalf("buckets = %+v, want offset 0 and counts %v", buckets, want)
		}
	}
	assertInvariant(t, a)
}

func TestMergeDifferentScalesAndQuantilePrecision(t *testing.T) {
	a, err := New(WithMaxSize(160), WithMaxScale(10))
	if err != nil {
		t.Fatal(err)
	}
	b, err := New(WithMaxSize(160), WithMaxScale(4))
	if err != nil {
		t.Fatal(err)
	}

	var values []float64
	for i := 0; i < 200; i++ {
		value := math.Pow(10, -2+4*float64(i)/199)
		values = append(values, value)
		if err := a.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	for i := 0; i < 100; i++ {
		value := math.Pow(10, 2*float64(i)/99)
		values = append(values, value)
		if err := b.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	if a.Scale() == b.Scale() {
		t.Fatalf("test requires different pre-merge scales, both are %d", a.Scale())
	}

	var expectedSum float64
	for _, value := range values {
		expectedSum += value
	}
	minimumScale := a.Scale()
	if b.Scale() < minimumScale {
		minimumScale = b.Scale()
	}
	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}

	if a.Count() != uint64(len(values)) {
		t.Fatalf("Count() = %d, want %d", a.Count(), len(values))
	}
	if math.Abs(a.Sum()-expectedSum) > math.Abs(expectedSum)*1e-12 {
		t.Fatalf("Sum() = %g, want %g", a.Sum(), expectedSum)
	}
	if a.Scale() > minimumScale {
		t.Fatalf("merged scale %d is higher than input minimum %d", a.Scale(), minimumScale)
	}
	assertInvariant(t, a)

	sorted := append([]float64(nil), values...)
	sort.Float64s(sorted)
	for _, percentile := range []float64{0.50, 0.95, 0.99} {
		got, ok := a.Quantile(percentile)
		if !ok {
			t.Fatalf("Quantile(%g) returned !ok", percentile)
		}
		want := exactQuantile(sorted, percentile)
		relativeError := math.Abs(got-want) / math.Abs(want)
		if relativeError > 0.12 {
			t.Errorf("Quantile(%g) = %g, exact approx %g, relative error %.4f > 0.12", percentile, got, want, relativeError)
		}
	}
}

func exactQuantile(sorted []float64, q float64) float64 {
	if len(sorted) == 0 {
		return math.NaN()
	}
	position := q * float64(len(sorted)-1)
	lower := int(math.Floor(position))
	upper := int(math.Ceil(position))
	if lower == upper {
		return sorted[lower]
	}
	fraction := position - float64(lower)
	return sorted[lower] + (sorted[upper]-sorted[lower])*fraction
}

func TestMergeRaisesZeroThresholdAndMovesCoveredBuckets(t *testing.T) {
	a, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	b, err := New(WithMaxSize(160), WithMaxScale(20), WithZeroThreshold(0.01))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{0.001, 10} {
		if err := a.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	for _, value := range []float64{0.005, 20} {
		if err := b.Record(value); err != nil {
			t.Fatal(err)
		}
	}

	if err := a.Merge(b); err != nil {
		t.Fatal(err)
	}
	if a.ZeroThreshold() != 0.01 {
		t.Fatalf("ZeroThreshold() = %g, want 0.01", a.ZeroThreshold())
	}
	if a.ZeroCount() != 2 {
		t.Fatalf("ZeroCount() = %d, want 2", a.ZeroCount())
	}
	if a.PositiveBuckets().Total() != 2 {
		t.Fatalf("positive total = %d, want 2", a.PositiveBuckets().Total())
	}
	if minimum, _ := a.Min(); minimum != 0.001 {
		t.Fatalf("Min() = %g, want 0.001", minimum)
	}
	if maximum, _ := a.Max(); maximum != 20 {
		t.Fatalf("Max() = %g, want 20", maximum)
	}
	assertInvariant(t, a)
}

func TestSnapshotRoundTripAndMerge(t *testing.T) {
	source, err := New(WithMaxSize(48), WithMaxScale(8), WithZeroThreshold(0.1))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{-1000, -1, 0.01, 0.5, 4, 1000} {
		if err := source.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	snapshot := source.Snapshot()
	restored, err := FromSnapshot(snapshot, Config{MaxSize: 48})
	if err != nil {
		t.Fatal(err)
	}

	if restored.Scale() != source.Scale() || restored.Count() != source.Count() ||
		restored.Sum() != source.Sum() || restored.ZeroCount() != source.ZeroCount() {
		t.Fatal("snapshot round trip changed histogram metadata")
	}
	if got, want := restored.PositiveBuckets(), source.PositiveBuckets(); got.Offset != want.Offset || !equalCounts(got.Counts, want.Counts) {
		t.Fatal("snapshot round trip changed positive buckets")
	}
	if got, want := restored.NegativeBuckets(), source.NegativeBuckets(); got.Offset != want.Offset || !equalCounts(got.Counts, want.Counts) {
		t.Fatal("snapshot round trip changed negative buckets")
	}
	assertInvariant(t, restored)
}

func TestMergeSelfDoublesCounts(t *testing.T) {
	histogram, err := New(WithMaxSize(32), WithMaxScale(5))
	if err != nil {
		t.Fatal(err)
	}
	for _, value := range []float64{0, 1, 10, -10} {
		if err := histogram.Record(value); err != nil {
			t.Fatal(err)
		}
	}
	if err := histogram.Merge(histogram); err != nil {
		t.Fatal(err)
	}
	if histogram.Count() != 8 || histogram.ZeroCount() != 2 {
		t.Fatalf("self merge: count=%d zero=%d, want 8 and 2", histogram.Count(), histogram.ZeroCount())
	}
	assertInvariant(t, histogram)
}

func TestMergeDistantFullRangeHistogramsReducesBeforeAllocation(t *testing.T) {
	low, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	high, err := New(WithMaxSize(160), WithMaxScale(20))
	if err != nil {
		t.Fatal(err)
	}
	if err := low.Record(math.SmallestNonzeroFloat64); err != nil {
		t.Fatal(err)
	}
	if err := high.Record(math.MaxFloat64); err != nil {
		t.Fatal(err)
	}
	if err := low.Merge(high); err != nil {
		t.Fatal(err)
	}
	if low.Scale() > -2 {
		t.Fatalf("merged scale = %d, want multi-level reduction", low.Scale())
	}
	if low.Count() != 2 {
		t.Fatalf("Count() = %d, want 2", low.Count())
	}
	assertInvariant(t, low)
}

func equalCounts(a, b []uint64) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
