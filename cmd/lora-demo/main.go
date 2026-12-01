// Command lora-demo runs deterministic Multi-LoRA slot scheduling scenarios
// and prints the state-transition trace and fairness comparison. It only uses
// the standard library and the local lora package.
package main

import (
	"fmt"
	"os"

	"prescreen.local/ps-4a36da12ac/lora"
)

func main() {
	fmt.Println("=== Multi-LoRA VRAM slot scheduler demo (deterministic ticks) ===")
	demoPinnedSlotSafety()
	fmt.Println()
	demoAntiStarvation()
}

func printTrace(events []lora.Event, types ...lora.EventType) {
	want := make(map[lora.EventType]bool, len(types))
	for _, t := range types {
		want[t] = true
	}
	for _, ev := range events {
		if !want[ev.Type] {
			continue
		}
		switch ev.Type {
		case lora.EvLoadBlocked, lora.EvRequestTimeout:
			fmt.Printf("  t=%-3d %-16s adapter=%-4s %s %s\n",
				ev.Tick, ev.Type, ev.Adapter, ev.Reason, ev.Detail)
		case lora.EvLoadStarted, lora.EvLoadCompleted, lora.EvEvictStarted,
			lora.EvEvictCompleted:
			fmt.Printf("  t=%-3d %-16s adapter=%-4s slot=%d ref=%d %s->%s %s %s\n",
				ev.Tick, ev.Type, ev.Adapter, ev.Slot, ev.RefCount,
				ev.From, ev.To, ev.Reason, ev.Detail)
		case lora.EvBatchPlanned, lora.EvBatchCompleted:
			fmt.Printf("  t=%-3d %-16s batch=%s %s\n", ev.Tick, ev.Type, ev.BatchID, ev.Detail)
		}
	}
}

// demoPinnedSlotSafety shows that a sole VRAM slot pinned by an in-flight
// batch is never evicted: the cold adapter is blocked until the batch drains.
func demoPinnedSlotSafety() {
	fmt.Println("[1] Pinned-slot reference-count safety (MaxActiveLoRAs=1, StepTicks=10)")
	cfg := lora.DefaultConfig()
	cfg.MaxActiveLoRAs = 1
	cfg.MaxHostLoRAs = 4
	cfg.MaxLoRAsPerBatch = 1
	cfg.StepTicks = 10
	cfg.ValidateEachTick = true

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			{ID: "hot", Rank: 8, LoadTicksOverride: 1, FetchTicksOverride: 1},
			{ID: "cold", Rank: 8, LoadTicksOverride: 1, FetchTicksOverride: 1},
		},
		Horizon: 26,
		Arrivals: []lora.Arrival{
			{At: 0, Request: lora.NewRequest("h1", "hot", 8, lora.SLOStandard, 0, 1000)},
			{At: 1, Request: lora.NewRequest("c1", "cold", 8, lora.SLOStandard, 1, 1000)},
		},
	}
	res, err := lora.Run(cfg, script)
	if err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
	if len(res.ValidationErrors) != 0 {
		fmt.Println("invariant violations:")
		for _, v := range res.ValidationErrors {
			fmt.Println("  ", v)
		}
		os.Exit(1)
	}
	printTrace(res.Events,
		lora.EvLoadStarted, lora.EvLoadCompleted, lora.EvBatchPlanned,
		lora.EvBatchCompleted, lora.EvLoadBlocked, lora.EvEvictStarted, lora.EvEvictCompleted)
	fmt.Printf("  -> completed=%d timeouts=%d peakVRAM=%d violations=%d\n",
		res.Stats.Completed, res.Stats.TimedOut, res.Stats.PeakVRAMUsed, len(res.ValidationErrors))
}

// demoAntiStarvation compares the joint aging/SLO policy with a naive
// resident-first count policy under a sustained hot request stream.
func demoAntiStarvation() {
	fmt.Println("[2] Anti-starvation fairness (hot stream vs cold C1/C2, MaxLoRAsPerBatch=1)")
	build := func(policy lora.PolicyMode) lora.Config {
		cfg := lora.DefaultConfig()
		cfg.MaxActiveLoRAs = 2
		cfg.MaxHostLoRAs = 8
		cfg.MaxLoRAsPerBatch = 1
		cfg.StepTicks = 3
		cfg.Policy = policy
		cfg.Priority = lora.PriorityConfig{
			WaitPerTick: 1, SLOWeight: 2, CountWeight: 4, ResidentBonus: 30,
			StarvationThreshold: 6, StarvationBoost: 1_000_000,
		}
		cfg.ValidateEachTick = true
		return cfg
	}

	script := lora.Script{
		Adapters: []lora.AdapterSpec{
			{ID: "HOT", Rank: 16, LoadTicksOverride: 1, FetchTicksOverride: 1},
			{ID: "C1", Rank: 8, LoadTicksOverride: 2, FetchTicksOverride: 1},
			{ID: "C2", Rank: 8, LoadTicksOverride: 2, FetchTicksOverride: 1},
		},
		Horizon: 110,
	}
	for tick := lora.Tick(0); tick <= 40; tick++ {
		for k := 0; k < 5; k++ {
			script.Arrivals = append(script.Arrivals, lora.Arrival{
				At: tick,
				Request: lora.NewRequest(fmt.Sprintf("hot-%d-%d", tick, k), "HOT", 16,
					lora.SLOStandard, tick, 1000),
			})
		}
	}
	script.Arrivals = append(script.Arrivals,
		lora.Arrival{At: 1, Request: lora.NewRequest("c1", "C1", 8, lora.SLOBestEffort, 1, 1000)},
		lora.Arrival{At: 2, Request: lora.NewRequest("c2", "C2", 8, lora.SLOCritical, 2, 1000)},
	)

	for _, mode := range []struct {
		name   string
		policy lora.PolicyMode
	}{
		{"joint(age+SLO boost)", lora.PolicyJoint},
		{"naive(resident-first)", lora.PolicyResidentFirst},
	} {
		res, err := lora.Run(build(mode.policy), script)
		if err != nil {
			fmt.Fprintln(os.Stderr, err)
			os.Exit(1)
		}
		c1 := findDemoRequest(res, "c1")
		c2 := findDemoRequest(res, "c2")
		fmt.Printf("  %-22s C1 admit=%d done=%d wait=%d | C2 admit=%d done=%d wait=%d | timeouts=%d violations=%d\n",
			mode.name, c1.AdmitTick, c1.CompleteTick, c1.AdmitTick-c1.Arrival,
			c2.AdmitTick, c2.CompleteTick, c2.AdmitTick-c2.Arrival,
			res.Stats.TimedOut, len(res.ValidationErrors))
	}
}

func findDemoRequest(res *lora.Result, id string) *lora.Request {
	for _, r := range res.Requests {
		if r.ID == id {
			return r
		}
	}
	return nil
}
