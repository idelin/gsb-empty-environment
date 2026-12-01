package lora_test

import (
	"fmt"

	"prescreen.local/ps-4a36da12ac/lora"
)

// ExampleRun drives a small deterministic script through lora.Run and prints
// the resulting accounting and per-request timing.
func ExampleRun() {
	cfg := lora.DefaultConfig()
	cfg.MaxActiveLoRAs = 2
	cfg.MaxHostLoRAs = 4
	cfg.MaxLoRAsPerBatch = 2
	cfg.StepTicks = 2
	cfg.ValidateEachTick = true

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			{ID: "tenant-a/lora7", Rank: 16, LoadTicksOverride: 2, FetchTicksOverride: 1},
			{ID: "tenant-b/lora8", Rank: 8, LoadTicksOverride: 1, FetchTicksOverride: 1},
		},
		Horizon: 12,
		Arrivals: []lora.Arrival{
			{At: 0, Request: lora.NewRequest("a-1", "tenant-a/lora7", 16, lora.SLOCritical, 0, 50)},
			{At: 0, Request: lora.NewRequest("b-1", "tenant-b/lora8", 8, lora.SLOStandard, 0, 50)},
			{At: 1, Request: lora.NewRequest("a-2", "tenant-a/lora7", 16, lora.SLOStandard, 1, 50)},
		},
	}
	res, err := lora.Run(cfg, script)
	if err != nil {
		panic(err)
	}
	fmt.Printf("completed=%d timedOut=%d evictions=%d peakVRAM=%d maxKinds=%d violations=%d\n",
		res.Stats.Completed, res.Stats.TimedOut, res.Stats.Evictions,
		res.Stats.PeakVRAMUsed, res.Stats.MaxBatchKinds, len(res.ValidationErrors))
	for _, r := range res.Requests {
		fmt.Printf("%s %s admit=%d done=%d\n", r.ID, r.State, r.AdmitTick, r.CompleteTick)
	}
	// Output:
	// completed=3 timedOut=0 evictions=0 peakVRAM=2 maxKinds=1 violations=0
	// a-1 Completed admit=3 done=5
	// a-2 Completed admit=3 done=5
	// b-1 Completed admit=2 done=4
}
