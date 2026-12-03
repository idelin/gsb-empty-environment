package theta_test

import (
	"math"
	"testing"

	theta "prescreen.local/ps-9e30909d60/theta"
)

func TestHash64DeterministicAndSeedSensitive(t *testing.T) {
	h1 := theta.Hash64([]byte("metric:user:42"), theta.DefaultSeed)
	h2 := theta.Hash64([]byte("metric:user:42"), theta.DefaultSeed)
	if h1 != h2 {
		t.Fatal("Hash64 is not deterministic for the same input/seed")
	}
	if h1 == theta.Hash64([]byte("metric:user:42"), 1) {
		t.Fatal("Hash64 ignores the seed")
	}
	if h1 == theta.HashString("metric:user:42", theta.DefaultSeed) {
		// HashString must agree with Hash64 on the same bytes.
	} else {
		t.Fatal("HashString disagrees with Hash64 on the same string bytes")
	}
	if theta.Hash64(nil, theta.DefaultSeed) == theta.Hash64([]byte{}, theta.DefaultSeed) == false {
		t.Fatal("empty input hashing is unstable")
	}
}

func TestUnitMappingRangeAndMonotone(t *testing.T) {
	if theta.Unit(0) != 0 {
		t.Fatalf("Unit(0) = %v, want 0", theta.Unit(0))
	}
	maxU := theta.Unit(math.MaxUint64)
	if maxU < 1-1e-15 || maxU > 1 {
		t.Fatalf("Unit(MaxUint64) = %v out of expected near-1 range", maxU)
	}
	for h := uint64(0); h < 1_000_000; h += 997 {
		if theta.Unit(h) > theta.Unit(h+1) {
			t.Fatal("Unit is not monotone")
		}
	}
}

// TestHashUniformity verifies the 64-bit hash behaves like an unbiased random
// mapping into [0,1): mean near 0.5, even bucket occupancy and no collisions
// on a large sequential key stream.
func TestHashUniformity(t *testing.T) {
	const n = 200_000
	const buckets = 16
	counts := make([]int, buckets)
	seen := make(map[uint64]struct{}, n)
	var sum float64

	for i := 0; i < n; i++ {
		h := theta.HashString("uniform-key-"+itoa(i), theta.DefaultSeed)
		u := theta.Unit(h)
		if u < 0 || u > 1 {
			t.Fatalf("Unit out of [0,1]: %v", u)
		}
		sum += u
		b := int(u * buckets)
		if b >= buckets {
			b = buckets - 1
		}
		counts[b]++
		seen[h] = struct{}{}
	}

	mean := sum / n
	if math.Abs(mean-0.5) > 0.004 {
		t.Errorf("mean normalized hash = %.5f, want ~0.5 (tolerance 0.004)", mean)
	}

	expected := float64(n) / buckets
	var chi2 float64
	maxRelDev := 0.0
	for _, c := range counts {
		d := float64(c) - expected
		chi2 += d * d / expected
		if rel := math.Abs(d) / expected; rel > maxRelDev {
			maxRelDev = rel
		}
	}
	// df = 15; the 99.9% chi-square critical value is ~30.6.  Use a generous
	// bound so the test guards against a broken mixer without flaking.
	if chi2 > 45 {
		t.Errorf("bucket chi-square = %.2f too high (counts=%v)", chi2, counts)
	}
	if maxRelDev > 0.06 {
		t.Errorf("max bucket relative deviation = %.3f too large (counts=%v)", maxRelDev, counts)
	}
	if len(seen) != n {
		t.Errorf("hash collisions: %d distinct of %d keys", len(seen), n)
	}
	t.Logf("uniformity: mean=%.5f chi2=%.1f maxRelDev=%.3f unique=%d/%d",
		mean, chi2, maxRelDev, len(seen), n)
}

func itoa(i int) string {
	if i == 0 {
		return "0"
	}
	var buf [20]byte
	pos := len(buf)
	for i > 0 {
		pos--
		buf[pos] = byte('0' + i%10)
		i /= 10
	}
	return string(buf[pos:])
}
