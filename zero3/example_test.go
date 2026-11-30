package zero3_test

import (
	"fmt"

	"prescreen.local/ps-1f88ff14cc/zero3"
)

// A tiny transformer-like model with tied embedding/LM-head weights, one
// checkpointed block, no_sync gradient accumulation and a hard memory budget.
func ExampleSimulate() {
	model := zero3.Model{
		Params: []zero3.Param{
			{ID: 0, Name: "embed+lmhead", Bytes: 64 << 20},
			{ID: 1, Name: "block1", Bytes: 32 << 20},
			{ID: 2, Name: "block2", Bytes: 32 << 20},
		},
		Layers: []zero3.Layer{
			{Name: "embed", ParamIDs: []int{0}, FwdTime: 3, BwdTime: 3, ActBytes: 4 << 20},
			{Name: "b1", ParamIDs: []int{1}, FwdTime: 5, BwdTime: 6, ActBytes: 8 << 20, Checkpoint: true},
			{Name: "b2", ParamIDs: []int{2}, FwdTime: 5, BwdTime: 6, ActBytes: 8 << 20},
			{Name: "lmhead", ParamIDs: []int{0}, FwdTime: 3, BwdTime: 3, ActBytes: 4 << 20},
		},
	}
	res := zero3.Simulate(model, zero3.Config{
		DP:            8,
		MicroBatches:  4,
		NoSync:        true,
		PrefetchLimit: 2,
		MemBudget:     260 << 20,
		Bandwidth:     100 << 30, // 100 GB/s effective
	})
	if err := res.Validate(); err != nil {
		panic(err)
	}
	fmt.Printf("ops=%d total=%.3f peak=%dMiB degraded=%d oom=%v\n",
		len(res.Ops), res.TotalTime, res.Peak.Total/(1<<20),
		res.PrefetchDegraded, res.OOM)
	fmt.Printf("peak shards=%dMiB full=%dMiB grads=%dMiB acts=%dMiB\n",
		res.Peak.ParamShards/(1<<20), res.Peak.FullParams/(1<<20),
		res.Peak.Grads/(1<<20), res.Peak.Activations/(1<<20))
	// Output:
	// ops=87 total=156.009 peak=252MiB degraded=7 oom=false
	// peak shards=16MiB full=96MiB grads=128MiB acts=12MiB
}
