// Command kllcheck runs the KLL package's headline validation scenario:
// million-value skewed/multimodal streams, a multi-level distributed merge
// tree, monotonicity and the theoretical O(1/sqrt(k)) error envelope.
//
// Run from the module root:
//
//	go run ./cmd/kllcheck
//
// It prints a report and exits non-zero if any acceptance check fails.
package main

import (
	"fmt"
	"math"
	"math/rand"
	"os"
	"sort"

	"prescreen.local/ps-7fb9487506/kll"
)

type distribution int

const (
	distUniform distribution = iota
	distSkew
	distMultimodal
)

func generate(kind distribution, n int, seed int64) []float64 {
	rng := rand.New(rand.NewSource(seed))
	values := make([]float64, n)
	for i := range values {
		switch kind {
		case distUniform:
			values[i] = rng.Float64() * 1000
		case distSkew:
			values[i] = math.Exp(rng.NormFloat64() * 1.2)
		case distMultimodal:
			mix := rng.Float64()
			switch {
			case mix < 0.25:
				values[i] = -500 + rng.NormFloat64()*30
			case mix < 0.70:
				values[i] = rng.NormFloat64() * 8
			case mix < 0.90:
				values[i] = 400 + rng.NormFloat64()*60
			default:
				values[i] = 1200 + rng.NormFloat64()*120
			}
		}
	}
	return values
}

func ksDistance(sketch *kll.Sketch, truth []float64, grid int) float64 {
	sortedTruth := append([]float64(nil), truth...)
	sort.Float64s(sortedTruth)
	n := len(sortedTruth)
	step := n / grid
	if step < 1 {
		step = 1
	}
	maxErr := 0.0
	for i := 0; i < n; i += step {
		err := math.Abs(sketch.CDF(sortedTruth[i]) - float64(i+1)/float64(n))
		if err > maxErr {
			maxErr = err
		}
	}
	return maxErr
}

func rankError(sketch *kll.Sketch, truth []float64, phi float64) float64 {
	sortedTruth := append([]float64(nil), truth...)
	sort.Float64s(sortedTruth)
	index := int(phi * float64(len(sortedTruth)))
	if index >= len(sortedTruth) {
		index = len(sortedTruth) - 1
	}
	return math.Abs(sketch.CDF(sortedTruth[index]) - phi)
}

func monotoneQuantiles(sketch *kll.Sketch, steps int) bool {
	previous := math.Inf(-1)
	for i := 0; i <= steps; i++ {
		q := sketch.Quantile(float64(i) / float64(steps))
		if q < previous {
			return false
		}
		previous = q
	}
	return true
}

var failures int

func check(name string, ok bool, detail string) {
	status := "PASS"
	if !ok {
		status = "FAIL"
		failures++
	}
	fmt.Printf("  [%s] %-42s %s\n", status, name, detail)
}

func main() {
	fmt.Println("KLL Sketch validation (standard library only)")
	fmt.Printf("  capacity sequence k=200: %v\n\n", kll.CapacitySequence(200))

	const n = 1_000_000
	const k = 200

	fmt.Println("Single-stream million-value checks (k=200):")
	for _, tc := range []struct {
		name string
		kind distribution
		seed int64
	}{
		{"uniform", distUniform, 9001},
		{"skewed log-normal", distSkew, 9002},
		{"four-mode multimodal", distMultimodal, 9003},
	} {
		values := generate(tc.kind, n, tc.seed)
		sketch := kll.NewWithSeed(k, tc.seed+10_000)
		for _, x := range values {
			sketch.Add(x)
		}
		ks := ksDistance(sketch, values, 8000)
		r50 := rankError(sketch, values, 0.50)
		r95 := rankError(sketch, values, 0.95)
		r99 := rankError(sketch, values, 0.99)
		mono := monotoneQuantiles(sketch, 1000)
		detail := fmt.Sprintf("KS=%.5f (bound %.4f) rankErr P50=%.4f P95=%.4f P99=%.4f retained=%d monotone=%v",
			ks, kll.RankErrorBound(k), r50, r95, r99, sketch.NumRetained(), mono)
		check(tc.name+" KS within theoretical bound", ks <= kll.RankErrorBound(k), detail)
		check(tc.name+" high-precision KS < 0.05", ks < 0.05, fmt.Sprintf("KS=%.5f", ks))
		check(tc.name+" quantile monotonicity", mono, "phi sweep 0..1")
		check(tc.name+" fixed memory O(k)", sketch.NumRetained() < 5000,
			fmt.Sprintf("retained=%d height=%d count=%d", sketch.NumRetained(), sketch.Height(), sketch.Count()))
	}

	fmt.Println("\nDistributed binary tree merge (16 shards x 62,500 multimodal):")
	const shards = 16
	const perShard = 62_500
	level := make([]*kll.Sketch, shards)
	pooled := make([]float64, 0, shards*perShard)
	for i := 0; i < shards; i++ {
		values := generate(distMultimodal, perShard, int64(500+i))
		shard := kll.NewWithSeed(k, int64(700+i))
		for _, x := range values {
			shard.Add(x)
		}
		level[i] = shard
		pooled = append(pooled, values...)
	}
	rounds := 0
	for len(level) > 1 {
		next := make([]*kll.Sketch, 0, (len(level)+1)/2)
		for i := 0; i < len(level); i += 2 {
			if i+1 < len(level) {
				parent := kll.NewWithSeed(k, int64(900+rounds*100+i))
				parent.Merge(level[i])
				parent.Merge(level[i+1])
				next = append(next, parent)
			} else {
				next = append(next, level[i])
			}
		}
		level = next
		rounds++
	}
	root := level[0]
	treeKS := ksDistance(root, pooled, 8000)
	treeR99 := rankError(root, pooled, 0.99)
	check("tree root exact count", root.Count() == int64(shards*perShard),
		fmt.Sprintf("count=%d", root.Count()))
	check("tree merge KS within bound", treeKS <= kll.RankErrorBound(k),
		fmt.Sprintf("rounds=%d KS=%.5f P99rankErr=%.4f retained=%d", rounds, treeKS, treeR99, root.NumRetained()))
	check("tree merge high precision", treeKS < 0.05, fmt.Sprintf("KS=%.5f", treeKS))
	check("tree root monotone", monotoneQuantiles(root, 1000), "phi sweep 0..1")

	fmt.Println("\nError scaling O(1/sqrt(k)) on 300k uniform streams:")
	for _, kk := range []int{32, 64, 128, 200} {
		var maxKS float64
		for seed := int64(1); seed <= 3; seed++ {
			values := generate(distUniform, 300_000, 10_000+seed)
			sketch := kll.NewWithSeed(kk, 20_000+seed)
			for _, x := range values {
				sketch.Add(x)
			}
			if ks := ksDistance(sketch, values, 3000); ks > maxKS {
				maxKS = ks
			}
		}
		scaled := maxKS * math.Sqrt(float64(kk))
		check(fmt.Sprintf("k=%d scaling envelope KS*sqrt(k)<1.5", kk), scaled < 1.5,
			fmt.Sprintf("maxKS=%.5f KS*sqrt(k)=%.3f bound=%.4f", maxKS, scaled, kll.RankErrorBound(kk)))
	}

	fmt.Println()
	if failures == 0 {
		fmt.Println("ALL VALIDATION CHECKS PASSED")
		return
	}
	fmt.Printf("%d CHECK(S) FAILED\n", failures)
	os.Exit(1)
}
