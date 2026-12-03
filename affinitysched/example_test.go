package affinitysched_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-9930520222/affinitysched"
)

// Example demonstrates affinity dispatch, memory backpressure accounting and
// the statistics returned after a run.
func Example() {
	tasks := []affinitysched.Task{
		{
			ID:          "extract",
			EstMemory:   200,
			OutputBytes: 300,
			RunDuration: 10 * time.Millisecond,
			Inputs: []affinitysched.ShardRef{
				{ShardID: "hot", Size: 1024, Affinity: []string{"node-a"}},
			},
		},
		{
			ID:          "load",
			EstMemory:   150,
			OutputBytes: 0,
			RunDuration: 5 * time.Millisecond,
			DependsOn:   []string{"extract"},
		},
	}
	nodes := []affinitysched.Node{
		{ID: "node-a", MemoryLimit: 4096, HighWatermark: 0.8},
		{ID: "node-b", MemoryLimit: 4096, HighWatermark: 0.8},
	}
	cfg := affinitysched.DefaultConfig()
	cfg.StealQueueThreshold = 2

	scheduler, err := affinitysched.NewScheduler(tasks, nodes, cfg)
	if err != nil {
		panic(err)
	}
	stats, err := scheduler.Run()
	if err != nil {
		panic(err)
	}
	fmt.Println("completed:", stats.TasksCompleted)
	fmt.Println("spilled:", stats.TasksSpilled)
	// Output:
	// completed: 2
	// spilled: 0
}
