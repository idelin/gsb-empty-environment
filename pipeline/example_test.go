package pipeline_test

import (
	"fmt"

	"prescreen.local/ps-0c94214df7/pipeline"
)

func ExampleGeneratePlan_interleaved() {
	cfg := pipeline.Config{
		Stages:           2,
		VirtualStages:    2,
		MicroBatches:     4,
		ActivationMemory: []int{10, 20, 30, 40},
		Strategy:         pipeline.Interleaved1F1B,
	}
	plan, err := pipeline.GeneratePlan(cfg)
	if err != nil {
		fmt.Println("error:", err)
		return
	}
	if err := plan.Validate(); err != nil {
		fmt.Println("invalid plan:", err)
		return
	}
	report, err := plan.Simulate()
	if err != nil {
		fmt.Println("simulation error:", err)
		return
	}
	fmt.Println("deadlock-free:", report.DeadlockFree)
	fmt.Println("dependencies:", report.Dependencies)
	fmt.Println("memory bounds:", report.MemoryBounds)
	fmt.Println("makespan:", report.Makespan)
	fmt.Println("rank 0 actions:", len(plan.RankActions[0]))
	// Output:
	// deadlock-free: true
	// dependencies: true
	// memory bounds: true
	// makespan: 20
	// rank 0 actions: 40
}

func ExampleStrategy_string() {
	fmt.Println(pipeline.GPipe, pipeline.OneF1B, pipeline.Interleaved1F1B)
	// Output: GPipe 1F1B Interleaved1F1B
}
