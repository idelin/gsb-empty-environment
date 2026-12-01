package lora

import "fmt"

// PolicyMode selects the batching/load ranking policy.
type PolicyMode int

const (
	// PolicyJoint is the default joint decision policy: resident-hit
	// aggregation is balanced against wait-age and SLO urgency, with a
	// starvation boost that guarantees cold adapters eventually rise to the
	// top.
	PolicyJoint PolicyMode = iota
	// PolicyResidentFirst is a naive baseline used by fairness comparisons:
	// Ready adapters are ranked by batch size first and cold loads are FIFO
	// by arrival; wait age and SLO never boost priority.
	PolicyResidentFirst
)

// PriorityConfig controls the joint scoring function.
//
//	score = WaitPerTick*age + SLOWeight*sloRank + CountWeight*requests
//	      + ResidentBonus (Ready only) + StarvationBoost (age >= threshold)
//
// Ties are broken deterministically by oldest arrival tick and then adapter
// ID, so no map iteration or wall clock influences decisions.
type PriorityConfig struct {
	WaitPerTick         float64
	SLOWeight           float64
	CountWeight         float64
	ResidentBonus       float64
	StarvationThreshold Tick
	StarvationBoost     float64
}

// DefaultPriority returns the recommended joint priority weights. The
// starvation boost is large enough to dominate all linear terms once a
// request has waited beyond StarvationThreshold.
func DefaultPriority() PriorityConfig {
	return PriorityConfig{
		WaitPerTick:         1,
		SLOWeight:           2,
		CountWeight:         4,
		ResidentBonus:       30,
		StarvationThreshold: 8,
		StarvationBoost:     1_000_000,
	}
}

// Config is the fixed node topology and scheduling parameters. All fields are
// deterministic simulation units; there is no wall-clock or I/O dependence.
type Config struct {
	// MaxActiveLoRAs is the number of fixed VRAM LoRA slots.
	MaxActiveLoRAs int
	// MaxHostLoRAs is the number of fixed CPU host-cache slots.
	MaxHostLoRAs int
	// MaxLoRAsPerBatch is the hard upper bound on distinct adapter IDs in
	// one dispatched batch. It must not exceed MaxActiveLoRAs because every
	// adapter in a batch must be resident simultaneously.
	MaxLoRAsPerBatch int
	// StepTicks is the simulated compute duration of one dispatched batch.
	StepTicks Tick

	// PCIeBytesPerTick converts adapter weight bytes into host->VRAM load
	// latency when an explicit override is absent.
	PCIeBytesPerTick int64
	// DiskBytesPerTick converts weight bytes into storage->host fetch
	// latency on a cold host miss.
	DiskBytesPerTick int64
	// BaseLoadTicks is the fixed per-load PCIe setup cost.
	BaseLoadTicks Tick
	// BaseFetchTicks is the fixed per-fetch setup cost.
	BaseFetchTicks Tick

	// Policy selects the ranking policy.
	Policy PolicyMode
	// Priority tunes PolicyJoint.
	Priority PriorityConfig

	// ValidateEachTick makes the deterministic Simulator run internal
	// invariant checks after every tick (reference counts, slot caps,
	// state consistency).
	ValidateEachTick bool
}

// DefaultConfig returns a balanced node configuration.
func DefaultConfig() Config {
	return Config{
		MaxActiveLoRAs:   4,
		MaxHostLoRAs:     8,
		MaxLoRAsPerBatch: 4,
		StepTicks:        4,
		PCIeBytesPerTick: 32 << 20, // 32 MiB/tick (~32 GB/s at 1 ms ticks)
		DiskBytesPerTick: 8 << 20,  // 8 MiB/tick
		BaseLoadTicks:    1,
		BaseFetchTicks:   2,
		Policy:           PolicyJoint,
		Priority:         DefaultPriority(),
	}
}

// withDefaults fills zero-valued timing/weight fields while leaving explicit
// topology values to validate.
func (c Config) withDefaults() Config {
	d := DefaultConfig()
	if c.StepTicks == 0 {
		c.StepTicks = d.StepTicks
	}
	if c.PCIeBytesPerTick == 0 {
		c.PCIeBytesPerTick = d.PCIeBytesPerTick
	}
	if c.DiskBytesPerTick == 0 {
		c.DiskBytesPerTick = d.DiskBytesPerTick
	}
	if c.BaseLoadTicks == 0 {
		c.BaseLoadTicks = d.BaseLoadTicks
	}
	if c.BaseFetchTicks == 0 {
		c.BaseFetchTicks = d.BaseFetchTicks
	}
	if c.Priority == (PriorityConfig{}) {
		c.Priority = d.Priority
	}
	return c
}

// validate checks the topology and timing constraints.
func (c Config) validate() error {
	if c.MaxActiveLoRAs < 1 {
		return fmt.Errorf("lora: MaxActiveLoRAs must be >= 1, got %d", c.MaxActiveLoRAs)
	}
	if c.MaxHostLoRAs < 1 {
		return fmt.Errorf("lora: MaxHostLoRAs must be >= 1, got %d", c.MaxHostLoRAs)
	}
	if c.MaxLoRAsPerBatch < 1 {
		return fmt.Errorf("lora: MaxLoRAsPerBatch must be >= 1, got %d", c.MaxLoRAsPerBatch)
	}
	if c.MaxLoRAsPerBatch > c.MaxActiveLoRAs {
		return fmt.Errorf("lora: MaxLoRAsPerBatch=%d cannot exceed MaxActiveLoRAs=%d",
			c.MaxLoRAsPerBatch, c.MaxActiveLoRAs)
	}
	if c.StepTicks < 1 {
		return fmt.Errorf("lora: StepTicks must be >= 1, got %d", c.StepTicks)
	}
	if c.PCIeBytesPerTick <= 0 {
		return fmt.Errorf("lora: PCIeBytesPerTick must be positive")
	}
	if c.DiskBytesPerTick <= 0 {
		return fmt.Errorf("lora: DiskBytesPerTick must be positive")
	}
	if c.Priority.WaitPerTick < 0 || c.Priority.SLOWeight < 0 ||
		c.Priority.CountWeight < 0 || c.Priority.ResidentBonus < 0 ||
		c.Priority.StarvationBoost < 0 {
		return fmt.Errorf("lora: priority weights must be non-negative")
	}
	if c.Priority.StarvationThreshold < 1 {
		return fmt.Errorf("lora: StarvationThreshold must be >= 1")
	}
	if c.Policy != PolicyJoint && c.Policy != PolicyResidentFirst {
		return fmt.Errorf("lora: unknown policy mode %d", c.Policy)
	}
	return nil
}

// loadDuration computes the VRAM load duration for a spec. When fromHost is
// true the weights are already in the CPU host cache and only PCIe transfer
// is paid; otherwise storage->host fetch is added.
func (c Config) loadDuration(spec AdapterSpec, fromHost bool) Tick {
	pcie := spec.LoadTicksOverride
	if pcie <= 0 {
		pcie = c.BaseLoadTicks + Tick((spec.WeightBytes+c.PCIeBytesPerTick-1)/c.PCIeBytesPerTick)
	}
	if fromHost {
		return pcie
	}
	fetch := spec.FetchTicksOverride
	if fetch <= 0 {
		fetch = c.BaseFetchTicks + Tick((spec.WeightBytes+c.DiskBytesPerTick-1)/c.DiskBytesPerTick)
	}
	return fetch + pcie
}
