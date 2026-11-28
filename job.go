package gang

import (
	"fmt"
	"math"
	"time"
)

// TopologyRequirement is a hard placement constraint. Requirements apply to
// each worker independently, except SAME_RACK, which applies to all nodes used
// by the whole gang.
type TopologyRequirement string

const (
	// StrictNVLink requires every worker's GPUs to be in one NVLink island.
	StrictNVLink TopologyRequirement = "STRICT_NVLINK"
	// SameNUMA requires every worker's GPUs to be in one NUMA domain.
	SameNUMA TopologyRequirement = "SAME_NUMA"
	// SameRack requires all worker nodes to be in the same rack.
	SameRack TopologyRequirement = "SAME_RACK"
	// AnyTopology imposes no topology hard constraint; allocation is still
	// optimized by communication cost.
	AnyTopology TopologyRequirement = "ANY"

	// Aliases with the conventional exported spellings.
	TopologyStrictNVLink = StrictNVLink
	TopologySameNUMA     = SameNUMA
	TopologySameRack     = SameRack
	TopologyAny          = AnyTopology

	// Uppercase aliases mirror the values used by the job specification.
	STRICT_NVLINK = StrictNVLink
	SAME_NUMA     = SameNUMA
	SAME_RACK     = SameRack
	ANY           = AnyTopology
)

// Job is an atomic distributed-training gang declaration.
//
// TotalGPUs must equal GPUsPerWorker * workerCount. MinWorkers is the minimum
// gang width required by the runtime and therefore must not exceed workerCount.
// CheckpointAge is measured in hours and is used to derive the sink cost:
//
//	sunkGPUHours = allocatedGPUs * CheckpointAge
//
// RuntimeHours is optional. When a positive backfill runtime limit is
// configured, an active head-of-line reservation only admits jobs whose
// RuntimeHours is known and within that limit.
type Job struct {
	ID                  string              `json:"id"`
	TotalGPUs           int                 `json:"total_gpus"`
	GPUsPerWorker       int                 `json:"gpus_per_worker"`
	MinWorkers          int                 `json:"min_workers"`
	TopologyRequirement TopologyRequirement `json:"topology_requirement"`
	Priority            int                 `json:"priority"`
	CheckpointAge       float64             `json:"checkpoint_age"`

	// Optional scheduling hints.
	MinGPUMemoryMiB int64    `json:"min_gpu_memory_mib,omitempty"`
	RequiredNICs    []string `json:"required_nics,omitempty"`
	RuntimeHours    float64  `json:"runtime_hours,omitempty"`
}

// WorkerCount is the exact number of workers in the atomic gang.
func (j Job) WorkerCount() int {
	if j.GPUsPerWorker <= 0 {
		return 0
	}
	return j.TotalGPUs / j.GPUsPerWorker
}

// GPUCount returns the exact GPU count allocated by the gang.
func (j Job) GPUCount() int {
	return j.TotalGPUs
}

// Validate checks declaration consistency.
func (j Job) Validate() error {
	if j.ID == "" {
		return fmt.Errorf("%w: empty job ID", ErrInvalidJob)
	}
	if j.TotalGPUs <= 0 {
		return fmt.Errorf("%w: total_gpus must be positive", ErrInvalidJob)
	}
	if j.GPUsPerWorker <= 0 {
		return fmt.Errorf("%w: gpus_per_worker must be positive", ErrInvalidJob)
	}
	if j.TotalGPUs%j.GPUsPerWorker != 0 {
		return fmt.Errorf("%w: total_gpus (%d) is not divisible by gpus_per_worker (%d)",
			ErrInvalidJob, j.TotalGPUs, j.GPUsPerWorker)
	}
	if j.MinWorkers < 0 {
		return fmt.Errorf("%w: min_workers must not be negative", ErrInvalidJob)
	}
	workers := j.WorkerCount()
	if j.MinWorkers > workers {
		return fmt.Errorf("%w: min_workers (%d) exceeds the gang width (%d)",
			ErrInvalidJob, j.MinWorkers, workers)
	}
	if math.IsNaN(j.CheckpointAge) || math.IsInf(j.CheckpointAge, 0) || j.CheckpointAge < 0 {
		return fmt.Errorf("%w: checkpoint_age must be a finite non-negative number", ErrInvalidJob)
	}
	if math.IsNaN(j.RuntimeHours) || math.IsInf(j.RuntimeHours, 0) || j.RuntimeHours < 0 {
		return fmt.Errorf("%w: runtime_hours must be a finite non-negative number", ErrInvalidJob)
	}
	if j.MinGPUMemoryMiB < 0 {
		return fmt.Errorf("%w: min_gpu_memory_mib must not be negative", ErrInvalidJob)
	}
	switch j.TopologyRequirement {
	case StrictNVLink, SameNUMA, SameRack, AnyTopology, "":
	default:
		return fmt.Errorf("%w: unknown topology requirement %q", ErrInvalidJob, j.TopologyRequirement)
	}
	return nil
}

// EffectiveTopology treats an empty requirement as ANY.
func (j Job) EffectiveTopology() TopologyRequirement {
	if j.TopologyRequirement == "" {
		return AnyTopology
	}
	return j.TopologyRequirement
}

// SunkGPUHours is the checkpoint-loss cost of evicting the whole job.
func (j Job) SunkGPUHours(allocatedGPUs int) float64 {
	if allocatedGPUs < 0 {
		allocatedGPUs = 0
	}
	return float64(allocatedGPUs) * j.CheckpointAge
}

// SunkCost is the GPU-hours at risk if the whole declared gang is evicted.
func (j Job) SunkCost() float64 {
	return j.SunkGPUHours(j.TotalGPUs)
}

// JobStatus is the scheduler-visible lifecycle state of a submitted job.
type JobStatus string

const (
	JobPending   JobStatus = "PENDING"
	JobRunning   JobStatus = "RUNNING"
	JobPreempted JobStatus = "PREEMPTED"
	JobCompleted JobStatus = "COMPLETED"
	JobCancelled JobStatus = "CANCELLED"
)

// WorkerPlacement is the GPUs assigned to one worker. A worker never spans
// nodes, which keeps each distributed rank's local devices coherent.
type WorkerPlacement struct {
	JobID       string
	WorkerIndex int
	NodeID      string
	RackID      string
	NUMAIDs     []string
	IslandIDs   []string
	GPUIDs      []string
}

// PlacementScore is lexicographically optimized by the allocator.
type PlacementScore struct {
	// CommunicationCost is the sum of pairwise GPU LinkCost values.
	CommunicationCost int64
	// NodesUsed prefers a compact allocation that consumes fewer machines.
	NodesUsed int
	// RacksUsed is a deterministic tie breaker for cross-rack allocations.
	RacksUsed int
	// FragmentedNodes counts used nodes that still have free GPUs after the
	// allocation. It protects whole 8-GPU machines from avoidable splitting.
	FragmentedNodes int
	// ResidualGPUs is the number of free GPUs left on used nodes.
	ResidualGPUs int
	// MaxSwitchHops is the worst inter-node switch distance in the allocation.
	MaxSwitchHops int
}

func (s PlacementScore) betterThan(other PlacementScore) bool {
	if s.CommunicationCost != other.CommunicationCost {
		return s.CommunicationCost < other.CommunicationCost
	}
	if s.NodesUsed != other.NodesUsed {
		return s.NodesUsed < other.NodesUsed
	}
	if s.RacksUsed != other.RacksUsed {
		return s.RacksUsed < other.RacksUsed
	}
	if s.FragmentedNodes != other.FragmentedNodes {
		return s.FragmentedNodes < other.FragmentedNodes
	}
	if s.ResidualGPUs != other.ResidualGPUs {
		return s.ResidualGPUs < other.ResidualGPUs
	}
	return s.MaxSwitchHops < other.MaxSwitchHops
}

// BetterThan reports whether s is lexicographically preferable to other.
func (s PlacementScore) BetterThan(other PlacementScore) bool {
	return s.betterThan(other)
}

// Allocation is an all-or-nothing gang placement.
type Allocation struct {
	JobID     string
	Workers   []WorkerPlacement
	GPUIDs    []string
	NodeIDs   []string
	RackIDs   []string
	Score     PlacementScore
	CreatedAt time.Time
}
