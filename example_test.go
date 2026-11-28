package cascades

import "fmt"

func ExampleOptimizer_Optimize() {
	a := NewTable("A", 1000, map[string]ColumnStats{
		"id":  {Distinct: 1000, Min: 1, Max: 1000},
		"grp": {Distinct: 10, Min: 1, Max: 10},
	})
	a.Indexes = []Index{NewIndex("a_grp", Col("A", "grp"))}
	b := NewTable("B", 1000, map[string]ColumnStats{
		"aid": {Distinct: 1000, Min: 1, Max: 1000},
	})

	query := InnerJoin(
		Scan("A"),
		Scan("B"),
		Eq(Col("A", "id"), Col("B", "aid")),
	)
	plan, err := NewOptimizer(NewCatalog(a, b)).OptimizeNoPrune(query, NoProps())
	if err != nil {
		panic(err)
	}
	fmt.Println(plan.HasOperator(HashJoin) || plan.HasOperator(MergeJoin))
	// Output: true
}
