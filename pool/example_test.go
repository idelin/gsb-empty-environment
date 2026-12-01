package pool_test

import (
	"fmt"
	"time"

	"prescreen.local/ps-0c15a1d3e8/pool"
)

// ExampleManager_burstCoalescing shows a burst of five requests with
// MaxConcurrency=2 being packed into three cold-start instances: the first
// request on each instance triggers the cold start and the remaining burst
// requests are coalesced onto the free slots. Advancing the injected clock
// by the cold-start duration and calling Tick makes all instances ready.
func ExampleManager_burstCoalescing() {
	clock := pool.NewFakeClock(time.Date(2026, 1, 1, 0, 0, 0, 0, time.UTC))
	manager := pool.NewManager(clock)
	cfg := pool.Config{
		FunctionID:        "demo",
		MaxConcurrency:    2,
		MinInstances:      0,
		MaxInstances:      4,
		ColdStartDuration: 100 * time.Millisecond,
		ScaleDownCooldown: time.Second,
		PeakWindow:        10 * time.Second,
	}
	if err := manager.Register(cfg); err != nil {
		panic(err)
	}

	for i := 1; i <= 5; i++ {
		assignment, err := manager.Submit(cfg.FunctionID, fmt.Sprintf("req-%d", i))
		if err != nil {
			panic(err)
		}
		fmt.Printf("req-%d: %s -> %s\n", i, assignment.Placement, assignment.InstanceID)
	}

	snap, _ := manager.Snapshot(cfg.FunctionID)
	fmt.Printf("coldStarts=%d coalesced=%d instances=%d queued=%d\n",
		snap.Stats.ColdStarts, snap.Stats.CoalescedRequests, len(snap.Instances), snap.QueueLength)

	clock.Advance(cfg.ColdStartDuration)
	manager.Tick()

	snap, _ = manager.Snapshot(cfg.FunctionID)
	loads := make([]int, len(snap.Instances))
	states := make([]string, len(snap.Instances))
	for i, in := range snap.Instances {
		loads[i] = in.Load
		states[i] = string(in.State)
	}
	fmt.Printf("afterReady: states=%v loads=%v\n", states, loads)

	// Output:
	// req-1: cold_start -> demo-inst-0001
	// req-2: coalesced -> demo-inst-0001
	// req-3: cold_start -> demo-inst-0002
	// req-4: coalesced -> demo-inst-0002
	// req-5: cold_start -> demo-inst-0003
	// coldStarts=3 coalesced=2 instances=3 queued=0
	// afterReady: states=[active active active] loads=[2 2 1]
}
