package kll_test

import (
	"math"
	"math/rand"
	"testing"

	"prescreen.local/ps-7fb9487506/kll"
)

// TestMillionScaleDistributions runs the headline validation: one million
// observations per distribution (uniform, strongly skewed log-normal and
// four-mode multimodal), checking the theoretical KLL error envelope, a
// tight high-precision target, query monotonicity and the fixed O(k)
// footprint.
func TestMillionScaleDistributions(t *testing.T) {
	cases := []struct {
		name      string
		kind      streamKind
		dataSeed  int64
		k         int
		ksLimit   float64
		rankLimit float64
	}{
		{name: "uniform", kind: streamUniform, dataSeed: 9001, k: 200, ksLimit: 0.05, rankLimit: 0.03},
		{name: "skew-lognormal", kind: streamSkew, dataSeed: 9002, k: 200, ksLimit: 0.06, rankLimit: 0.05},
		{name: "multimodal", kind: streamMultimodal, dataSeed: 9003, k: 200, ksLimit: 0.05, rankLimit: 0.03},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			values, clean := makeStream(tc.kind, 1_000_000, tc.dataSeed)
			truth := sortedCopy(clean)
			sketch := kll.NewWithSeed(tc.k, tc.dataSeed+10_000)
			for _, x := range values {
				sketch.Add(x)
			}

			if sketch.Count() != int64(len(clean)) {
				t.Fatalf("Count = %d, want %d", sketch.Count(), len(clean))
			}

			ks := ksDistance(sketch, truth, 8000)
			bound := kll.RankErrorBound(tc.k)
			r50 := rankErrorAtTrueQuantile(sketch, truth, 0.50)
			r95 := rankErrorAtTrueQuantile(sketch, truth, 0.95)
			r99 := rankErrorAtTrueQuantile(sketch, truth, 0.99)
			r999 := rankErrorAtTrueQuantile(sketch, truth, 0.999)
			t.Logf("N=1e6 k=%d KS=%.5f bound=%.4f rankErr P50=%.5f P95=%.5f P99=%.5f P999=%.5f retained=%d height=%d",
				tc.k, ks, bound, r50, r95, r99, r999, sketch.NumRetained(), sketch.Height())

			if ks > bound {
				t.Fatalf("KS %.5f exceeds theoretical upper bound %.4f", ks, bound)
			}
			if ks > tc.ksLimit {
				t.Fatalf("KS %.5f exceeds high-precision target %.2f", ks, tc.ksLimit)
			}
			for phi, err := range map[float64]float64{0.5: r50, 0.95: r95, 0.99: r99} {
				if err > tc.rankLimit {
					t.Fatalf("rank error at P%.0f = %.5f exceeds %.2f", phi*100, err, tc.rankLimit)
				}
			}
			if r999 > 0.02 {
				t.Fatalf("P999 rank error %.5f too large", r999)
			}

			phis := linspace(0, 1, 1001)
			if qs := sketch.Quantiles(phis); !monotoneNonDecreasing(qs) {
				t.Fatal("Quantile sweep over [0,1] is not monotone")
			}
			xs := linspace(truth[0], truth[len(truth)-1], 1001)
			cdfs := make([]float64, len(xs))
			for i, x := range xs {
				cdfs[i] = sketch.CDF(x)
			}
			if !monotoneNonDecreasing(cdfs) {
				t.Fatal("CDF sweep over data range is not monotone")
			}

			if retained := sketch.NumRetained(); retained > 5000 {
				t.Fatalf("retained %d exceeds fixed-memory budget 5000 for k=%d", retained, tc.k)
			}
			if height := sketch.Height(); height > 64 {
				t.Fatalf("height %d unexpectedly large", height)
			}
		})
	}
}

// TestMillionScaleNaNFiltering verifies silent NaN removal at scale: the
// exact count and the accuracy are computed over the clean observations.
func TestMillionScaleNaNFiltering(t *testing.T) {
	values, clean := makeStream(streamNaN, 1_000_000, 9100)
	if len(clean) > 990_000 || len(clean) < 940_000 {
		t.Fatalf("expected ~95%% clean values, got %d", len(clean))
	}
	truth := sortedCopy(clean)
	sketch := kll.NewWithSeed(200, 9101)
	for _, x := range values {
		sketch.Add(x)
	}
	if sketch.Count() != int64(len(clean)) {
		t.Fatalf("Count = %d, want clean %d", sketch.Count(), len(clean))
	}
	ks := ksDistance(sketch, truth, 8000)
	t.Logf("NaN stream: clean=%d KS=%.5f retained=%d", len(clean), ks, sketch.NumRetained())
	if ks > 0.05 {
		t.Fatalf("KS after NaN filtering %.5f too large", ks)
	}
	for _, phi := range []float64{0.5, 0.95, 0.99} {
		q := sketch.Quantile(phi)
		if math.IsNaN(q) {
			t.Fatalf("Quantile(%v) is NaN", phi)
		}
	}
}

// TestMultiLevelTreeMerge builds a binary merge tree over 16 equal shards
// (1,000,000 multimodal observations total) and checks the root against the
// exact pooled stream, plus a sequential merge baseline.
func TestMultiLevelTreeMerge(t *testing.T) {
	const shards = 16
	const perShard = 62_500
	k := 200

	leaves := make([]*kll.Sketch, shards)
	pooled := make([]float64, 0, shards*perShard)
	globalMin := math.Inf(1)
	globalMax := math.Inf(-1)
	for i := 0; i < shards; i++ {
		values, clean := makeStream(streamMultimodal, perShard, int64(500+i))
		shard := kll.NewWithSeed(k, int64(700+i))
		for _, x := range values {
			shard.Add(x)
		}
		leaves[i] = shard
		pooled = append(pooled, clean...)
		if mn, ok := shard.Min(); ok && mn < globalMin {
			globalMin = mn
		}
		if mx, ok := shard.Max(); ok && mx > globalMax {
			globalMax = mx
		}
	}
	truth := sortedCopy(pooled)

	// Balanced binary tree: parents are fresh sketches that merge children.
	level := leaves
	round := 0
	for len(level) > 1 {
		next := make([]*kll.Sketch, 0, (len(level)+1)/2)
		for i := 0; i < len(level); i += 2 {
			if i+1 < len(level) {
				parent := kll.NewWithSeed(k, int64(900+round*100+i))
				parent.Merge(level[i])
				parent.Merge(level[i+1])
				next = append(next, parent)
			} else {
				next = append(next, level[i])
			}
		}
		level = next
		round++
	}
	root := level[0]

	if root.Count() != int64(shards*perShard) {
		t.Fatalf("tree root Count = %d, want %d", root.Count(), shards*perShard)
	}
	if mn, _ := root.Min(); mn != globalMin {
		t.Fatalf("tree root Min = %v, want exact %v", mn, globalMin)
	}
	if mx, _ := root.Max(); mx != globalMax {
		t.Fatalf("tree root Max = %v, want exact %v", mx, globalMax)
	}
	ks := ksDistance(root, truth, 8000)
	r99 := rankErrorAtTrueQuantile(root, truth, 0.99)
	t.Logf("tree merge: rounds=%d KS=%.5f P99rankErr=%.5f retained=%d height=%d",
		round, ks, r99, root.NumRetained(), root.Height())
	if ks > kll.RankErrorBound(k) {
		t.Fatalf("tree KS %.5f exceeds bound %.4f", ks, kll.RankErrorBound(k))
	}
	if ks > 0.05 {
		t.Fatalf("tree KS %.5f exceeds precision target", ks)
	}
	if r99 > 0.03 {
		t.Fatalf("tree P99 rank error %.5f too large", r99)
	}
	if qs := root.Quantiles(linspace(0, 1, 501)); !monotoneNonDecreasing(qs) {
		t.Fatal("tree root Quantile sweep not monotone")
	}

	// Sequential merge baseline over the same leaves.
	sequential := kll.NewWithSeed(k, 777)
	for _, shard := range leaves {
		sequential.Merge(shard)
	}
	seqKS := ksDistance(sequential, truth, 8000)
	t.Logf("sequential merge KS=%.5f count=%d", seqKS, sequential.Count())
	if seqKS > 0.05 {
		t.Fatalf("sequential merge KS %.5f too large", seqKS)
	}
	if sequential.Count() != root.Count() {
		t.Fatalf("count mismatch tree=%d sequential=%d", root.Count(), sequential.Count())
	}
}

// TestUnbalancedTreeMerge covers merging sketches with very different
// heights and sample counts (including a single-item shard) through an
// irregular tree.
func TestUnbalancedTreeMerge(t *testing.T) {
	sizes := []int{12_345, 1, 99_999, 3_333, 500_000, 77_777, 250_000, 5_999}
	k := 128
	leaves := make([]*kll.Sketch, len(sizes))
	pooled := make([]float64, 0)
	for i, n := range sizes {
		kind := streamUniform
		if i%2 == 1 {
			kind = streamSkew
		}
		values, clean := makeStream(kind, n, int64(600+i))
		shard := kll.NewWithSeed(k, int64(800+i))
		for _, x := range values {
			shard.Add(x)
		}
		leaves[i] = shard
		pooled = append(pooled, clean...)
	}
	truth := sortedCopy(pooled)

	// Irregular fold: merge accumulator with each leaf in sequence, but
	// occasionally merge pairs to mimic a distributed tree of uneven nodes.
	root := kll.NewWithSeed(k, 4242)
	for i, shard := range leaves {
		if i%3 == 2 && i+1 < len(leaves) {
			pair := kll.NewWithSeed(k, int64(4300+i))
			pair.Merge(shard)
			pair.Merge(leaves[i+1])
			root.Merge(pair)
			// skip the leaf consumed into the pair
			leaves[i+1] = nil
		} else if shard != nil {
			root.Merge(shard)
		}
	}

	var wantCount int64
	for _, n := range sizes {
		wantCount += int64(n)
	}
	if root.Count() != wantCount {
		t.Fatalf("unbalanced merge count = %d, want %d", root.Count(), wantCount)
	}
	ks := ksDistance(root, truth, 5000)
	t.Logf("unbalanced tree sizes=%v total=%d KS=%.5f retained=%d height=%d",
		sizes, wantCount, ks, root.NumRetained(), root.Height())
	if ks > kll.RankErrorBound(k) {
		t.Fatalf("unbalanced KS %.5f exceeds bound %.4f", ks, kll.RankErrorBound(k))
	}
	if ks > 0.06 {
		t.Fatalf("unbalanced KS %.5f too large", ks)
	}
	if qs := root.Quantiles(linspace(0, 1, 301)); !monotoneNonDecreasing(qs) {
		t.Fatal("unbalanced root Quantile not monotone")
	}
}

// TestTheoreticalErrorBoundScaling checks the KLL O(1/sqrt(k)) rank-error
// scaling envelope over several k values and deterministic seeds.
func TestTheoreticalErrorBoundScaling(t *testing.T) {
	for _, k := range []int{32, 64, 128, 200} {
		var maxKS float64
		for seed := int64(1); seed <= 3; seed++ {
			values, clean := makeStream(streamUniform, 300_000, 10_000+seed)
			truth := sortedCopy(clean)
			sketch := kll.NewWithSeed(k, 20_000+seed)
			for _, x := range values {
				sketch.Add(x)
			}
			ks := ksDistance(sketch, truth, 3000)
			if ks > maxKS {
				maxKS = ks
			}
		}
		bound := kll.RankErrorBound(k)
		scaled := maxKS * math.Sqrt(float64(k))
		t.Logf("k=%3d maxKS=%.5f theoreticalBound(2/sqrt k)=%.4f KS*sqrt(k)=%.3f", k, maxKS, bound, scaled)
		if maxKS > bound {
			t.Fatalf("k=%d maxKS %.5f exceeds RankErrorBound %.4f", k, maxKS, bound)
		}
		// The KLL scaling law keeps KS*sqrt(k) within a fixed envelope.
		if scaled > 1.5 {
			t.Fatalf("k=%d scaling envelope violated: KS*sqrt(k)=%.3f > 1.5", k, scaled)
		}
	}
}

// BenchmarkAdd measures ingestion throughput and fixed-memory compaction.
func BenchmarkAdd(b *testing.B) {
	rng := rand.New(rand.NewSource(1234))
	sketch := kll.New(200)
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		sketch.Add(rng.Float64() * 1000)
	}
}

// BenchmarkQuantile measures a single P99 query on a populated sketch.
func BenchmarkQuantile(b *testing.B) {
	values, _ := makeStream(streamUniform, 200_000, 7)
	sketch := kll.NewWithSeed(200, 7)
	for _, x := range values {
		sketch.Add(x)
	}
	b.ResetTimer()
	for i := 0; i < b.N; i++ {
		_ = sketch.Quantile(0.99)
	}
}
