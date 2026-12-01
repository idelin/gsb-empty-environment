// Package lora implements an importable, zero-dependency Multi-LoRA adapter
// VRAM slot manager and request batching scheduler for a single multi-tenant
// LLM inference node.
//
// # Topology
//
// A node has a fixed number of VRAM LoRA slots (Config.MaxActiveLoRAs), a
// fixed number of CPU host-cache slots (Config.MaxHostLoRAs) and a hard cap
// on distinct LoRA kinds per dispatched batch
// (Config.MaxLoRAsPerBatch). Every request carries its target AdapterID,
// rank specification, SLO urgency and an absolute deadline.
//
// # Joint per-step decision
//
// At every scheduling step Scheduler.Plan (driven via Scheduler.OnTick)
// aggregates all queued requests by adapter and ranks demand groups with a
// composite score that balances:
//
//   - residency-hit aggregation (a Ready adapter gets a bonus, eliminating
//     PCIe load cost),
//   - wait-age growth,
//   - SLO urgency,
//   - batch aggregation size,
//   - a dominant starvation boost once a group waits beyond
//     PriorityConfig.StarvationThreshold.
//
// The highest-ranked Ready groups fill the batch up to MaxLoRAsPerBatch and
// pin per-request reference counts. Cold (Unloaded) groups are then admitted
// in priority order: a new load allocates a free VRAM slot or evicts the
// LRU Ready slot whose reference count (current batch plus in-flight
// batches) is zero and which has no queued demand. If every slot is pinned
// or loading, admission is deferred and a load_blocked event is emitted; the
// scheduler never force-evicts a pinned adapter.
//
// # State machine and latency tracking
//
// Each adapter tracks the explicit transition sequence
// Unloaded -> Loading -> Ready -> Evicting -> Unloaded together with load
// latency in ticks. The full ordered Event trace records every transition,
// batch, block, timeout and host-cache eviction.
//
// # Two usage modes
//
// Embedded server:
//
//	cfg := lora.DefaultConfig()
//	sched, _ := lora.New(cfg)
//	_ = sched.RegisterAdapter(lora.AdapterSpec{ID: "tenant-a/lora7", Rank: 16})
//	_ = sched.Submit(lora.NewRequest("r1", "tenant-a/lora7", 16, lora.SLOCritical, 0, 100))
//	for tick := lora.Tick(0); tick < 1000; tick++ {
//	    report := sched.OnTick(tick)
//	    if report.Plan.Batch != nil {
//	        // dispatch report.Plan.Batch.Groups to the inference engine;
//	        // completion is advanced automatically at Batch.End.
//	    }
//	}
//
// Deterministic simulation / verification:
//
//	result, err := lora.Run(cfg, lora.Script{Horizon: 500, Arrivals: ...})
//	_ = result.Events
//	_ = result.ValidationErrors
//
// The package imports only the Go standard library.
package lora
