package skewjoin_test

import (
	"context"
	"fmt"

	"prescreen.local/ps-d2b91acd2b/skewjoin"
)

type exKey int64

type exOrder struct{ User int64 }

type exAccount struct{ ID int64 }

// ExamplePlanner_Plan shows the end-to-end skew-aware flow: detect the 90%
// hot key, let the cost model pick Split-and-Broadcast, execute on concurrent
// workers and cross-check against the single-machine reference join.
func ExamplePlanner_Plan() {
	env := skewjoin.NewEnv[exKey, exOrder, exAccount](
		skewjoin.DefaultHash[exKey],
		func(exKey) int { return 8 },
		func(exOrder) int { return 8 },
		func(exAccount) int { return 8 },
	)

	var left []skewjoin.Row[exKey, exOrder]
	for i := 0; i < 40; i++ {
		left = append(left, skewjoin.Row[exKey, exOrder]{
			ID: int64(i + 1), Key: exKey(0), Value: exOrder{User: 0},
		})
	}
	right := []skewjoin.Row[exKey, exAccount]{
		{ID: 1, Key: exKey(0), Value: exAccount{ID: 100}},
		{ID: 2, Key: exKey(0), Value: exAccount{ID: 200}},
	}

	planner, err := skewjoin.NewPlanner(skewjoin.Config[exKey, exOrder, exAccount]{
		Workers:   4,
		Env:       env,
		Threshold: 0.30,
		Sample:    skewjoin.SampleOptions{Ratio: 0.25, Seed: 1},
	})
	if err != nil {
		panic(err)
	}

	plan, err := planner.Plan(left, right)
	if err != nil {
		panic(err)
	}
	result, err := skewjoin.NewCluster(env).Execute(context.Background(), plan.Distribution)
	if err != nil {
		panic(err)
	}
	reference := skewjoin.ReferenceJoin(left, right)

	fmt.Println("strategy:", plan.Strategy)
	fmt.Println("heavy keys:", len(plan.HeavyKeys))
	fmt.Println("matches:", len(result.Matches))
	fmt.Println("identical to reference:", skewjoin.PairMultisetEqual(result.Matches, reference))

	// Output:
	// strategy: split_and_broadcast
	// heavy keys: 1
	// matches: 80
	// identical to reference: true
}
