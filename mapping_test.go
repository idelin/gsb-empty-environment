package exponentialhistogram

import (
	"math"
	"testing"
)

func mustIndex(t *testing.T, value float64, scale int) int {
	t.Helper()
	index, err := MapToIndex(value, scale)
	if err != nil {
		t.Fatalf("MapToIndex(%g, %d): %v", value, scale, err)
	}
	return index
}

func exactPowerIndex(exponent, scale int) int {
	if scale >= 0 {
		return (exponent << uint(scale)) - 1
	}
	shift := uint(-scale)
	quotient := exponent >> shift
	if exponent&((int(1)<<shift)-1) != 0 {
		quotient++
	}
	return quotient - 1
}

func TestMapToIndexExactPowers(t *testing.T) {
	scales := []int{-10, -5, -3, -1, 0, 1, 5, 20}
	for _, scale := range scales {
		for exponent := -1074; exponent <= 1023; exponent++ {
			value := math.Ldexp(1, exponent)
			got := mustIndex(t, value, scale)
			want := exactPowerIndex(exponent, scale)
			if got != want {
				t.Fatalf("scale=%d exponent=%d value=%g: got index %d, want %d", scale, exponent, value, got, want)
			}
		}
	}
}

func TestMapToIndexPowerOfTwoBoundariesAreLeftOpen(t *testing.T) {
	scales := []int{-3, -1, 0, 1, 5, 20}
	for _, scale := range scales {
		for exponent := -20; exponent <= 20; exponent++ {
			if scale <= 0 {
				period := int(1) << uint(-scale)
				if exponent%period != 0 {
					continue
				}
			}
			value := math.Ldexp(1, exponent)
			index := mustIndex(t, value, scale)
			below := math.Nextafter(value, 0)
			above := math.Nextafter(value, math.Inf(1))

			if got := mustIndex(t, below, scale); got != index {
				t.Fatalf("scale=%d value=%g below: got %d, want boundary index %d", scale, value, got, index)
			}
			if got := mustIndex(t, above, scale); got != index+1 {
				t.Fatalf("scale=%d value=%g above: got %d, want %d", scale, value, got, index+1)
			}
			if lower := LowerBoundary(index, scale); !(below > lower) {
				t.Fatalf("scale=%d value=%g below %g not above lower boundary %g", scale, value, below, lower)
			}
			if upper := UpperBoundary(index, scale); value != upper {
				t.Fatalf("scale=%d value=%g should be upper boundary %g", scale, value, upper)
			}
		}
	}
}

func TestMapToIndexSubnormals(t *testing.T) {
	smallest := math.SmallestNonzeroFloat64
	tests := []struct {
		value float64
		want  int
	}{
		{smallest, -1075},
		{math.Float64frombits(2), -1074},
		{math.Float64frombits(3), -1073},
		{math.Nextafter(smallest, math.Inf(1)), -1074},
		{math.Ldexp(1, -1022), -1023},
		{math.Nextafter(math.Ldexp(1, -1022), math.Inf(1)), -1022},
	}
	for _, test := range tests {
		if got := mustIndex(t, test.value, 0); got != test.want {
			t.Errorf("MapToIndex(%g, 0) = %d, want %d", test.value, got, test.want)
		}
	}
}

func TestMapToIndexRejectsInvalidInput(t *testing.T) {
	for _, value := range []float64{0, -0, -1, math.NaN(), math.Inf(1), math.Inf(-1)} {
		if _, err := MapToIndex(value, 0); err == nil {
			t.Errorf("MapToIndex(%g) unexpectedly succeeded", value)
		}
	}
	for _, scale := range []int{MinMappingScale - 1, MaxMappingScale + 1} {
		if _, err := MapToIndex(1, scale); err == nil {
			t.Errorf("MapToIndex scale %d unexpectedly succeeded", scale)
		}
	}
}

func TestMapToIndexLandsInsideLeftOpenBucket(t *testing.T) {
	for scale := -10; scale <= 20; scale++ {
		for i := 0; i < 500; i++ {
			exponent := -300 + 600*float64(i)/499
			value := math.Pow(10, exponent/3)
			index := mustIndex(t, value, scale)
			lower := LowerBoundary(index, scale)
			upper := UpperBoundary(index, scale)
			if !(value > lower && value <= upper) {
				t.Fatalf("scale=%d value=%g index=%d interval=(%g, %g]", scale, value, index, lower, upper)
			}
		}
	}
}
