// Command skewjoin-demo runs a compact skew-aware join simulation: a 90%
// hot-key workload over 8 concurrent workers, prints the three-strategy
// network/memory cost model, executes every routing plan and verifies each
// result against the single-machine reference join.
package main

import (
	"context"
	"fmt"
	"os"

	"prescreen.local/ps-d2b91acd2b/skewjoin"
)

type key struct {
	ID   int64
	Null bool
}

type order struct {
	Region string
}

type account struct {
	Name string
}

func main() {
	const workers = 8
	env := &skewjoin.Env[key, order, account]{
		Hash:       skewjoin.DefaultHash[key],
		KeyBytes:   func(key) int { return 16 },
		LeftBytes:  func(o order) int { return 23 + len(o.Region) },
		RightBytes: func(a account) int { return 16 + len(a.Name) },
	}

	// 40,000 left rows: key {ID:0} is 90% skew; 64 tail keys share 10%.
	var left []skewjoin.Row[key, order]
	var id int64
	for i := 0; i < 36000; i++ {
		id++
		left = append(left, skewjoin.Row[key, order]{ID: id, Key: key{ID: 0}, Value: order{Region: "cn-east"}})
	}
	for k := int64(1); k <= 64; k++ {
		for i := 0; i < (4000 / 64); i++ {
			id++
			left = append(left, skewjoin.Row[key, order]{ID: id, Key: key{ID: k}, Value: order{Region: "cn-north"}})
		}
	}

	var right []skewjoin.Row[key, account]
	rid := int64(0)
	for i := 0; i < 2; i++ {
		rid++
		right = append(right, skewjoin.Row[key, account]{ID: rid, Key: key{ID: 0}, Value: account{Name: "system"}})
	}
	for k := int64(1); k <= 64; k++ {
		for i := 0; i < 3; i++ {
			rid++
			right = append(right, skewjoin.Row[key, account]{ID: rid, Key: key{ID: k}, Value: account{Name: "acct"}})
		}
	}

	planner, err := skewjoin.NewPlanner(skewjoin.Config[key, order, account]{
		Workers:   workers,
		Env:       env,
		Threshold: 0.30,
		Sample:    skewjoin.SampleOptions{Ratio: 0.1, Seed: 42},
	})
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	plan, err := planner.Plan(left, right)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}

	fmt.Printf("HeavyKeys: %d (selected strategy: %s)\n", len(plan.HeavyKeys), plan.Strategy)
	for _, h := range plan.Analysis.Heavy {
		fmt.Printf("  - key=%v count=%d share=%.1f%%\n", h.Key, h.Count, h.Share*100)
	}
	fmt.Printf("Selection reason: %s\n\n", plan.Reason)

	fmt.Println("Strategy cost model (exact ledger accounting):")
	fmt.Printf("  %-22s %12s %14s %12s %10s %10s\n",
		"strategy", "net bytes", "max mem bytes", "max rows", "row imb", "score")
	for _, s := range skewjoin.AllStrategies {
		c := plan.Costs[s]
		fmt.Printf("  %-22s %12d %14d %12d %9.2f %10.0f\n",
			string(s), c.NetworkBytes, c.MaxWorkerMemoryBytes, c.MaxWorkerRows, c.MaxRowImbalance, c.Score)
	}
	fmt.Println()

	reference := skewjoin.ReferenceJoin(left, right)
	cluster := skewjoin.NewCluster(env)
	allOK := true
	for _, s := range skewjoin.AllStrategies {
		dist, err := planner.Route(left, right, s)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		result, err := cluster.Execute(context.Background(), dist)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		ok := skewjoin.PairMultisetEqual(result.Matches, reference)
		allOK = allOK && ok
		fmt.Printf("  %-22s matches=%-8d identical-to-reference=%-5v clusterRowImbalance=%.4f\n",
			string(s), len(result.Matches), ok, result.Stats.MaxRowImbalance)
	}
	fmt.Println()
	if allOK {
		fmt.Println("VERIFIED: all three routing plans produce the exact single-machine result.")
	} else {
		fmt.Println("FAILURE: result mismatch detected.")
		os.Exit(1)
	}
}
