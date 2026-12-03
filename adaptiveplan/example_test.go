package adaptiveplan_test

import (
	"fmt"

	"prescreen.local/ps-ff459d12c6/adaptiveplan"
)

func ExampleCache_hotColdRouting() {
	statistics := adaptiveplan.NewStatistics()
	statistics.UpdateTableStats("orders", 1_000_000, &adaptiveplan.ColumnHistogram{
		Table:     "orders",
		Column:    "status",
		TotalRows: 1_000_000,
		MCVs: []adaptiveplan.MCVEntry{
			{Value: "hot", Rows: 900_000, Selectivity: 0.9},
			{Value: "cold", Rows: 1_000, Selectivity: 0.001},
		},
	})

	cache := adaptiveplan.NewCache(statistics, adaptiveplan.DefaultConfig())
	statement := adaptiveplan.Statement{
		Key:    "orders_by_status",
		Tables: []string{"orders"},
		Parameters: []adaptiveplan.ParameterSpec{
			{Name: "status", Table: "orders", Column: "status", Operator: adaptiveplan.OpEqual},
		},
	}

	cold, err := cache.Route(statement, adaptiveplan.Bindings{"status": "cold"})
	if err != nil {
		panic(err)
	}
	hot, err := cache.Route(statement, adaptiveplan.Bindings{"status": "hot"})
	if err != nil {
		panic(err)
	}

	fmt.Println(cold.Plan.Kind, cold.SelectedBucket)
	fmt.Println(hot.Plan.Kind, hot.SelectedBucket)

	// Output:
	// index_nested_loop low
	// full_scan high
}
