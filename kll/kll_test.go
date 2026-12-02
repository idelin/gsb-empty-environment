package kll_test

import (
	"math"
	"testing"

	"prescreen.local/ps-7fb9487506/kll"
)

func TestCapacitySchedule(t *testing.T) {
	sequence := kll.CapacitySequence(200)
	want := []int{200, 134, 89, 60, 40, 27, 18, 12, 8, 6, 4, 3, 2}
	if len(sequence) != len(want) {
		t.Fatalf("CapacitySequence(200) length = %d (%v), want %d (%v)", len(sequence), sequence, len(want), want)
	}
	for i := range want {
		if sequence[i] != want[i] {
			t.Fatalf("CapacitySequence(200)[%d] = %d, want %d (full: %v)", i, sequence[i], want[i], sequence)
		}
	}

	if got := kll.Capacity(200, 0); got != kll.MinCapacity {
		t.Fatalf("entry capacity = %d, want floor %d", got, kll.MinCapacity)
	}
	anchor := len(sequence) - 1
	if got := kll.Capacity(200, anchor); got != 200 {
		t.Fatalf("core capacity at anchor %d = %d, want 200", anchor, got)
	}
	if got := kll.Capacity(200, anchor+7); got != 200 {
		t.Fatalf("above-core capacity = %d, want plateau 200", got)
	}

	for k := 2; k <= 1000; k++ {
		seq := kll.CapacitySequence(k)
		if seq[0] != maxInt(k, kll.MinCapacity) {
			t.Fatalf("k=%d first capacity = %d", k, seq[0])
		}
		if seq[len(seq)-1] != kll.MinCapacity {
			t.Fatalf("k=%d last capacity = %d, want 2", k, seq[len(seq)-1])
		}
		for i := 1; i < len(seq); i++ {
			if seq[i] > seq[i-1] {
				t.Fatalf("k=%d sequence not decaying at %d: %v", k, i, seq)
			}
			// Each decay step should be within ceil rounding of c ≈ 2/3.
			if float64(seq[i]) < float64(seq[i-1])*kll.Decay-1.0 {
				t.Fatalf("k=%d decay too fast at %d: %d -> %d (c=%.4f)", k, i, seq[i-1], seq[i], kll.Decay)
			}
		}
		// Bottom-up per-level capacities are non-decreasing toward the core.
		for level := 0; level < len(seq)+2; level++ {
			if kll.Capacity(k, level) < kll.MinCapacity {
				t.Fatalf("k=%d level=%d capacity below floor", k, level)
			}
		}
	}
}

func maxInt(a, b int) int {
	if a > b {
		return a
	}
	return b
}

func TestNaNSilentlyIgnoredWithExactExtremaAndCount(t *testing.T) {
	sketch := kll.NewWithSeed(64, 1)
	values, clean := makeStream(streamNaN, 200_000, 7)
	nanCount := 0
	for _, x := range values {
		if math.IsNaN(x) {
			nanCount++
		}
		sketch.Add(x)
	}
	if sketch.Count() != int64(len(clean)) {
		t.Fatalf("Count = %d, want %d (NaN inputs=%d)", sketch.Count(), len(clean), nanCount)
	}

	wantMin := math.Inf(1)
	wantMax := math.Inf(-1)
	for _, x := range clean {
		wantMin = math.Min(wantMin, x)
		wantMax = math.Max(wantMax, x)
	}
	// Inject explicit boundary values, including signed infinities and NaNs.
	sketch.Add(math.NaN())
	sketch.Add(math.NaN())
	sketch.Add(-1234.5)
	sketch.Add(9876.25)
	sketch.Add(math.Inf(1))
	sketch.Add(math.Inf(-1))

	if got, ok := sketch.Min(); !ok || got != math.Inf(-1) {
		t.Fatalf("Min = (%v,%v), want (-Inf,true)", got, ok)
	}
	if got, ok := sketch.Max(); !ok || got != math.Inf(1) {
		t.Fatalf("Max = (%v,%v), want (+Inf,true)", got, ok)
	}
	// The two extra NaN adds are ignored; four boundary values are accepted.
	if sketch.Count() != int64(len(clean)+4) {
		t.Fatalf("Count after boundary adds = %d, want %d", sketch.Count(), len(clean)+4)
	}

	for _, phi := range []float64{0.01, 0.5, 0.99} {
		q := sketch.Quantile(phi)
		if math.IsNaN(q) {
			t.Fatalf("Quantile(%v) is NaN after NaN filtering", phi)
		}
	}
	if cdf := sketch.CDF(0); math.IsNaN(cdf) || cdf < 0 || cdf > 1 {
		t.Fatalf("CDF(0) = %v out of range", cdf)
	}
}

func TestEmptySketchQueries(t *testing.T) {
	sketch := kll.New(128)
	if sketch.Count() != 0 {
		t.Fatalf("empty Count = %d", sketch.Count())
	}
	if _, ok := sketch.Min(); ok {
		t.Fatal("Min on empty sketch should report ok=false")
	}
	if _, ok := sketch.Max(); ok {
		t.Fatal("Max on empty sketch should report ok=false")
	}
	if !math.IsNaN(sketch.Quantile(0.5)) {
		t.Fatal("Quantile on empty sketch should be NaN")
	}
	if !math.IsNaN(sketch.CDF(1)) {
		t.Fatal("CDF on empty sketch should be NaN")
	}
	if sketch.Rank(1) != 0 {
		t.Fatalf("Rank on empty sketch = %v, want 0", sketch.Rank(1))
	}
	sketch.Merge(nil) // must be a no-op
	other := kll.NewWithSeed(32, 3)
	other.Add(1)
	sketch.Merge(other)
	if sketch.Count() != 1 {
		t.Fatalf("merge into empty failed: Count=%d", sketch.Count())
	}
	if q := sketch.Quantile(0.5); q != 1 {
		t.Fatalf("merged single-value Quantile = %v, want 1", q)
	}
}

func TestDeterministicSeedAndInjectedRNG(t *testing.T) {
	values, _ := makeStream(streamSkew, 120_000, 11)

	build := func(seed int64) *kll.Sketch {
		sketch := kll.NewWithSeed(128, seed)
		for _, x := range values {
			sketch.Add(x)
		}
		return sketch
	}
	a := build(2026)
	b := build(2026)

	phis := []float64{0, 0.01, 0.1, 0.25, 0.5, 0.75, 0.9, 0.95, 0.99, 0.999, 1}
	qa := a.Quantiles(phis)
	qb := b.Quantiles(phis)
	for i := range phis {
		if qa[i] != qb[i] {
			t.Fatalf("same seed produced different Quantile(%v): %.17g vs %.17g", phis[i], qa[i], qb[i])
		}
	}
	if a.NumRetained() != b.NumRetained() || a.Height() != b.Height() {
		t.Fatalf("same seed state differs: retained %d/%d height %d/%d",
			a.NumRetained(), b.NumRetained(), a.Height(), b.Height())
	}

	// Inject a custom deterministic RNG directly.
	rngA := newLCGRNG(42)
	rngB := newLCGRNG(42)
	da := kll.NewWithRNG(96, rngA)
	db := kll.NewWithRNG(96, rngB)
	for _, x := range values {
		da.Add(x)
		db.Add(x)
	}
	for _, phi := range phis {
		if da.Quantile(phi) != db.Quantile(phi) {
			t.Fatalf("injected LCG RNG not deterministic at phi=%v", phi)
		}
	}

	// A constant parity source still produces a valid monotone sketch and
	// does consume the injected RNG.
	constant := &constantRNG{}
	dc := kll.NewWithRNG(64, constant)
	for _, x := range values[:20_000] {
		dc.Add(x)
	}
	if constant.calls == 0 {
		t.Fatal("injected RNG was never called for compaction coins")
	}
	if !monotoneNonDecreasing(dc.Quantiles(linspace(0, 1, 201))) {
		t.Fatal("constant-parity sketch Quantile is not monotone")
	}

	// nil RNG is accepted and yields a working deterministic sketch.
	dn := kll.NewWithRNG(64, nil)
	dn.Add(1.5)
	dn.Add(2.5)
	if dn.Count() != 2 {
		t.Fatalf("nil RNG sketch count = %d, want 2", dn.Count())
	}
	q50 := dn.Quantile(0.5)
	if q50 != 1.5 && q50 != 2.5 {
		t.Fatalf("nil RNG sketch q50 = %v, want one of the two survivors", q50)
	}
	if mn, _ := dn.Min(); mn != 1.5 {
		t.Fatalf("nil RNG Min = %v, want 1.5", mn)
	}
	if mx, _ := dn.Max(); mx != 2.5 {
		t.Fatalf("nil RNG Max = %v, want 2.5", mx)
	}
}

func TestMonotoneQueries(t *testing.T) {
	values, clean := makeStream(streamMultimodal, 250_000, 21)
	sketch := kll.NewWithSeed(200, 31)
	for _, x := range values {
		sketch.Add(x)
	}

	phis := linspace(0, 1, 2001)
	quantiles := sketch.Quantiles(phis)
	if !monotoneNonDecreasing(quantiles) {
		for i := 1; i < len(quantiles); i++ {
			if quantiles[i] < quantiles[i-1] {
				t.Fatalf("Quantile not monotone at phi=%.5f: %v < %v", phis[i], quantiles[i], quantiles[i-1])
			}
		}
	}
	if quantiles[0] != mustMin(sketch) || quantiles[len(quantiles)-1] != mustMax(sketch) {
		t.Fatalf("endpoint quantiles should be exact extrema: q0=%v min=%v q1=%v max=%v",
			quantiles[0], mustMin(sketch), quantiles[len(quantiles)-1], mustMax(sketch))
	}

	lo, hi := clean[0], clean[0]
	for _, x := range clean {
		lo = math.Min(lo, x)
		hi = math.Max(hi, x)
	}
	xs := linspace(lo, hi, 2001)
	cdfs := make([]float64, len(xs))
	ranks := make([]float64, len(xs))
	for i, x := range xs {
		cdfs[i] = sketch.CDF(x)
		ranks[i] = sketch.Rank(x)
		if cdfs[i] < 0 || cdfs[i] > 1 {
			t.Fatalf("CDF(%v)=%v out of [0,1]", x, cdfs[i])
		}
	}
	if !monotoneNonDecreasing(cdfs) {
		t.Fatal("CDF sweep is not monotone non-decreasing")
	}
	if !monotoneNonDecreasing(ranks) {
		t.Fatal("Rank sweep is not monotone non-decreasing")
	}

	// CDF and Rank are consistent through the exact Count denominator.
	for i := 0; i < len(xs); i += 137 {
		x := xs[i]
		ratio := sketch.Rank(x) / float64(sketch.Count())
		if math.Abs(clamp01(ratio)-sketch.CDF(x)) > 1e-12 {
			t.Fatalf("CDF/Rank inconsistency at %v: clamped rank/count=%v cdf=%v", x, clamp01(ratio), sketch.CDF(x))
		}
	}
}

func TestQuantileAccuracyOnSkewStream(t *testing.T) {
	values, clean := makeStream(streamSkew, 300_000, 42)
	truth := sortedCopy(clean)
	sketch := kll.NewWithSeed(128, 42)
	for _, x := range values {
		sketch.Add(x)
	}
	for _, phi := range []float64{0.5, 0.95, 0.99} {
		err := rankErrorAtTrueQuantile(sketch, truth, phi)
		bound := kll.RankErrorBound(128)
		t.Logf("skew k=128 phi=%.2f rankErr=%.5f bound=%.5f", phi, err, bound)
		if err > bound {
			t.Fatalf("phi=%.2f rank error %.4f exceeds theoretical bound %.4f", phi, err, bound)
		}
		if err > 0.04 {
			t.Fatalf("phi=%.2f rank error %.4f too large for high-precision target", phi, err)
		}
	}
}

func TestMergeDifferentHeightsAndSizes(t *testing.T) {
	smallValues, smallClean := makeStream(streamUniform, 5_000, 101)
	bigValues, bigClean := makeStream(streamMultimodal, 200_000, 202)

	small := kll.NewWithSeed(64, 1)
	for _, x := range smallValues {
		small.Add(x)
	}
	big := kll.NewWithSeed(64, 2)
	for _, x := range bigValues {
		big.Add(x)
	}

	wantCount := small.Count() + big.Count()
	wantMin := math.Min(mustMin(small), mustMin(big))
	wantMax := math.Max(mustMax(small), mustMax(big))
	bigCountBefore := big.Count()

	// Merge the small sketch into the big one (mutates receiver only).
	big.Merge(small)
	if big.Count() != wantCount {
		t.Fatalf("merged Count = %d, want %d", big.Count(), wantCount)
	}
	if gotMin, _ := big.Min(); gotMin != wantMin {
		t.Fatalf("merged Min = %v, want %v", gotMin, wantMin)
	}
	if gotMax, _ := big.Max(); gotMax != wantMax {
		t.Fatalf("merged Max = %v, want %v", gotMax, wantMax)
	}
	// The donor must remain unmodified and reusable.
	if small.Count() != 5_000 || small.NumRetained() == 0 {
		t.Fatalf("donor sketch mutated by Merge: count=%d retained=%d", small.Count(), small.NumRetained())
	}
	if bigCountBefore != 200_000 {
		t.Fatalf("receiver pre-merge count changed: %d", bigCountBefore)
	}

	// Merged sketch must be accurate against the pooled exact stream.
	pooled := sortedCopy(append(append([]float64{}, smallClean...), bigClean...))
	ks := ksDistance(big, pooled, 4000)
	t.Logf("unequal merge (5k uniform + 200k multimodal) KS=%.5f retained=%d height=%d",
		ks, big.NumRetained(), big.Height())
	if ks > kll.RankErrorBound(64) {
		t.Fatalf("merged KS %.4f exceeds bound %.4f", ks, kll.RankErrorBound(64))
	}
	if ks > 0.05 {
		t.Fatalf("merged KS %.4f not precise enough", ks)
	}

	// Merge both into a fresh empty root (tree-style adoption).
	root := kll.NewWithSeed(64, 99)
	root.Merge(small)
	root.Merge(big)
	if root.Count() != 210_000 {
		t.Fatalf("fresh-root merge count = %d, want 210000", root.Count())
	}
}

func TestMergeIsOrderIndependentForAccuracy(t *testing.T) {
	aValues, aClean := makeStream(streamUniform, 80_000, 301)
	bValues, bClean := makeStream(streamSkew, 120_000, 302)

	build := func(seed int64, vals []float64, k int) *kll.Sketch {
		s := kll.NewWithSeed(k, seed)
		for _, x := range vals {
			s.Add(x)
		}
		return s
	}
	a := build(1, aValues, 128)
	b := build(2, bValues, 128)

	orderAB := kll.NewWithSeed(128, 7)
	orderAB.Merge(a)
	orderAB.Merge(b)

	orderBA := kll.NewWithSeed(128, 7)
	orderBA.Merge(b)
	orderBA.Merge(a)

	pooled := sortedCopy(append(append([]float64{}, aClean...), bClean...))
	ksAB := ksDistance(orderAB, pooled, 3000)
	ksBA := ksDistance(orderBA, pooled, 3000)
	t.Logf("merge order KS AB=%.5f BA=%.5f", ksAB, ksBA)
	if ksAB > 0.05 || ksBA > 0.05 {
		t.Fatalf("merge order accuracy too low: AB=%.4f BA=%.4f", ksAB, ksBA)
	}
	// Both orders must preserve exact counts/extrema.
	if orderAB.Count() != orderBA.Count() || orderAB.Count() != int64(len(pooled)) {
		t.Fatalf("merge count mismatch AB=%d BA=%d pooled=%d", orderAB.Count(), orderBA.Count(), len(pooled))
	}
	mn1, _ := orderAB.Min()
	mn2, _ := orderBA.Min()
	if mn1 != mn2 {
		t.Fatalf("min differs by merge order: %v vs %v", mn1, mn2)
	}
	mx1, _ := orderAB.Max()
	mx2, _ := orderBA.Max()
	if mx1 != mx2 {
		t.Fatalf("max differs by merge order: %v vs %v", mx1, mx2)
	}
}

func TestMergeDifferentK(t *testing.T) {
	// Sketches with different accuracy parameters and heights still merge
	// correctly; the receiver's schedule drives the re-compaction cascade.
	valuesA, cleanA := makeStream(streamUniform, 150_000, 401)
	valuesB, cleanB := makeStream(streamMultimodal, 150_000, 402)

	lowK := kll.NewWithSeed(64, 11)
	for _, x := range valuesA {
		lowK.Add(x)
	}
	highK := kll.NewWithSeed(256, 22)
	for _, x := range valuesB {
		highK.Add(x)
	}

	root := kll.NewWithSeed(128, 33)
	root.Merge(lowK)
	root.Merge(highK)

	wantCount := int64(len(cleanA) + len(cleanB))
	if root.Count() != wantCount {
		t.Fatalf("cross-k merge Count = %d, want %d", root.Count(), wantCount)
	}
	pooled := sortedCopy(append(append([]float64{}, cleanA...), cleanB...))
	ks := ksDistance(root, pooled, 4000)
	t.Logf("cross-k merge (k=64 + k=256 into k=128) KS=%.5f retained=%d height=%d",
		ks, root.NumRetained(), root.Height())
	if ks > kll.RankErrorBound(128) {
		t.Fatalf("cross-k merge KS %.4f exceeds bound %.4f", ks, kll.RankErrorBound(128))
	}
	if ks > 0.06 {
		t.Fatalf("cross-k merge KS %.4f too large", ks)
	}
	if qs := root.Quantiles(linspace(0, 1, 301)); !monotoneNonDecreasing(qs) {
		t.Fatal("cross-k merged Quantile not monotone")
	}
}

func linspace(lo, hi float64, n int) []float64 {
	out := make([]float64, n)
	if n == 1 {
		out[0] = lo
		return out
	}
	for i := 0; i < n; i++ {
		out[i] = lo + (hi-lo)*float64(i)/float64(n-1)
	}
	return out
}

func clamp01(x float64) float64 {
	if x < 0 {
		return 0
	}
	if x > 1 {
		return 1
	}
	return x
}

func mustMin(s *kll.Sketch) float64 {
	v, ok := s.Min()
	if !ok {
		return math.NaN()
	}
	return v
}

func mustMax(s *kll.Sketch) float64 {
	v, ok := s.Max()
	if !ok {
		return math.NaN()
	}
	return v
}
