package qstats_test

import (
	"fmt"

	"prescreen.local/ps-0fd6a74862/qstats"
)

// ExampleCatalog shows the end-to-end planner workflow: build a catalog from
// a sample table, estimate a correlated conjunction and convert selectivity
// to a row cardinality.
func ExampleCatalog() {
	rows := []qstats.Row{
		{"province": "广东", "city": "广州"},
		{"province": "广东", "city": "广州"},
		{"province": "广东", "city": "深圳"},
		{"province": "浙江", "city": "杭州"},
		{"province": "浙江", "city": "杭州"},
	}
	cat, err := qstats.BuildCatalog(rows, qstats.Config{
		MCVSize:      8,
		HistBuckets:  4,
		JointMCVSize: 8,
	})
	if err != nil {
		panic(err)
	}

	pred := qstats.And(
		qstats.Eq("province", "广东"),
		qstats.Eq("city", "广州"),
	)
	sel, err := cat.Selectivity(pred)
	if err != nil {
		panic(err)
	}
	card, err := cat.Cardinality(pred, int64(len(rows)))
	if err != nil {
		panic(err)
	}
	fmt.Printf("selectivity=%.2f cardinality=%d\n", sel, card)
	// Output: selectivity=0.39 cardinality=2
}
