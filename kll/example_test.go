package kll_test

import (
	"fmt"
	"math/rand"

	"prescreen.local/ps-7fb9487506/kll"
)

// ExampleSketch demonstrates streaming ingestion, quantile/CDF queries and
// merging two independently sharded sketches.
func ExampleSketch() {
	sketch := kll.NewWithSeed(200, 2026)
	rng := rand.New(rand.NewSource(7))
	for i := 0; i < 100_000; i++ {
		sketch.Add(rng.Float64() * 1000)
	}

	min, _ := sketch.Min()
	max, _ := sketch.Max()
	fmt.Printf("n=%d min=%.1f max=%.1f\n", sketch.Count(), min, max)
	fmt.Printf("p50=%.1f p95=%.1f p99=%.1f cdf(900)=%.4f\n",
		sketch.Quantile(0.50), sketch.Quantile(0.95), sketch.Quantile(0.99), sketch.CDF(900))

	shard := kll.NewWithSeed(200, 2027)
	for i := 0; i < 50_000; i++ {
		shard.Add(rng.Float64() * 1000)
	}
	sketch.Merge(shard)
	fmt.Printf("merged n=%d p99=%.1f\n", sketch.Count(), sketch.Quantile(0.99))

	// Output:
	// n=100000 min=0.0 max=1000.0
	// p50=508.0 p95=929.1 p99=977.5 cdf(900)=0.9040
	// merged n=150000 p99=989.2
}
