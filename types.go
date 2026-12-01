// Package scheduler implements deterministic continuous batching and chunked
// prefill scheduling for an LLM inference runtime.
//
// The scheduler itself performs no tokenization and owns no model state. It
// models token work and KV-cache block reservation so that a runtime can turn
// each StepPlan into a model execution batch.
package scheduler

import (
	"fmt"
	"math"
)

// Phase identifies the kind of work performed by a batch item.
type Phase string

const (
	// PhasePrefill processes a contiguous chunk of the current prompt context.
	PhasePrefill Phase = "prefill"
	// PhaseDecode generates one token.
	PhaseDecode Phase = "decode"
)

// State is the lifecycle state of a request.
type State string

const (
	StateWaiting  State = "waiting"
	StatePrefill  State = "prefill"
	StateDecode   State = "decode"
	StateFinished State = "finished"
)

// PreemptionPolicy controls which resident sequence is evicted when KV-cache
// capacity cannot satisfy the current allocation.
type PreemptionPolicy string

const (
	// PreemptLowestPriorityThenNewest evicts the lowest-priority resident
	// sequence first and breaks ties by evicting the newest sequence.
	PreemptLowestPriorityThenNewest PreemptionPolicy = "lowest_priority_then_newest"
	// PreemptNewest evicts the newest eligible resident sequence.
	PreemptNewest PreemptionPolicy = "newest"
)

// ReservationAction describes a KV-cache block reservation change.
type ReservationAction string

const (
	ReservationReserve ReservationAction = "reserve"
	ReservationRelease ReservationAction = "release"
	ReservationPreempt ReservationAction = "preempt"
)

// Config contains all hard scheduling limits.
type Config struct {
	// MaxNumBatchedTokens is the hard token budget for one iteration.
	MaxNumBatchedTokens int
	// MaxNumSeqs is the maximum number of resident sequences.
	MaxNumSeqs int
	// KVBlockCapacity is the total number of physical KV blocks.
	KVBlockCapacity int
	// BlockSizeTokens is the number of context tokens in one KV block.
	// Zero selects the default of 16.
	BlockSizeTokens int
	// MaxPrefillChunkTokens optionally caps one sequence's prefill work in one
	// iteration. Zero means that only the shared token budget and KV capacity
	// limit a chunk.
	MaxPrefillChunkTokens int
	// AgingInterval is the number of waiting iterations that add one effective
	// priority level. Zero selects the default of 8. A negative value disables
	// aging.
	AgingInterval int64
	// PreemptionPolicy defaults to PreemptLowestPriorityThenNewest.
	PreemptionPolicy PreemptionPolicy
	// PreemptDecodesForPrefill allows a higher-priority prefill to evict a
	// lower-priority decode. It is false by default to protect decode TPOT.
	PreemptDecodesForPrefill bool
}

// DefaultConfig returns a usable baseline configuration.
func DefaultConfig() Config {
	return Config{
		MaxNumBatchedTokens: 512,
		MaxNumSeqs:          8,
		KVBlockCapacity:     256,
		BlockSizeTokens:     16,
		AgingInterval:       8,
		PreemptionPolicy:    PreemptLowestPriorityThenNewest,
	}
}

func normalizeConfig(cfg Config) (Config, error) {
	if cfg.MaxNumBatchedTokens <= 0 {
		return Config{}, fmt.Errorf("scheduler: MaxNumBatchedTokens must be positive")
	}
	if cfg.MaxNumSeqs <= 0 {
		return Config{}, fmt.Errorf("scheduler: MaxNumSeqs must be positive")
	}
	if cfg.KVBlockCapacity <= 0 {
		return Config{}, fmt.Errorf("scheduler: KVBlockCapacity must be positive")
	}
	if cfg.BlockSizeTokens == 0 {
		cfg.BlockSizeTokens = 16
	}
	if cfg.BlockSizeTokens < 0 {
		return Config{}, fmt.Errorf("scheduler: BlockSizeTokens cannot be negative")
	}
	maxInt := int(^uint(0) >> 1)
	if cfg.KVBlockCapacity > maxInt/cfg.BlockSizeTokens {
		return Config{}, fmt.Errorf("scheduler: KV cache size overflows int")
	}
	if cfg.MaxPrefillChunkTokens < 0 {
		return Config{}, fmt.Errorf("scheduler: MaxPrefillChunkTokens cannot be negative")
	}
	if cfg.AgingInterval == 0 {
		cfg.AgingInterval = 8
	}
	if cfg.PreemptionPolicy == "" {
		cfg.PreemptionPolicy = PreemptLowestPriorityThenNewest
	}
	switch cfg.PreemptionPolicy {
	case PreemptLowestPriorityThenNewest, PreemptNewest:
	default:
		return Config{}, fmt.Errorf("scheduler: unknown preemption policy %q", cfg.PreemptionPolicy)
	}
	return cfg, nil
}

// Request describes a sequence submitted to the scheduler.
type Request struct {
	ID           string
	PromptTokens int
	MaxNewTokens int
	Priority     int
	ArrivalStep  int64
}

// BatchItem is one sequence's work in an iteration. A sequence appears at most
// once per StepPlan, either as one decode token or one prefill chunk.
type BatchItem struct {
	RequestID string
	Phase     Phase
	Priority  int
	// StartToken is the zero-based token position at which this work starts in
	// the current compute context.
	StartToken int
	// NumTokens is the work size. Decode work is always exactly one token.
	NumTokens int
	// ContextTokens is the complete prompt or recompute context required by the
	// sequence in its current phase.
	ContextTokens int
	// PrefillOffsetAfter is the number of context tokens prefetched after this
	// item. It also equals the resident KV token count.
	PrefillOffsetAfter int
	// IsLastPrefillChunk is true when this item completes prefill. The sequence
	// transitions to StateDecode only after this chunk.
	IsLastPrefillChunk bool
	// KVBlocksAdded is the number of blocks reserved for this item.
	KVBlocksAdded int
	// KVBlocksAfter is the sequence's resident block count after the item.
	KVBlocksAfter int
	// GeneratedTokensAfter is the number of output tokens after this item.
	GeneratedTokensAfter int
}

// KVReservation is an ordered KV-cache block change produced by an iteration.
type KVReservation struct {
	RequestID string
	Action    ReservationAction
	Reason    string
	// DeltaBlocks is positive for allocation and negative for release.
	DeltaBlocks int
	// TotalBlocksBefore and TotalBlocksAfter are scheduler-wide block counts.
	TotalBlocksBefore int
	TotalBlocksAfter  int
	// RequestBlocksBefore and RequestBlocksAfter are per-sequence counts.
	RequestBlocksBefore int
	RequestBlocksAfter  int
}

// Preemption records an eviction and the allocation demand that caused it.
type Preemption struct {
	RequestID      string
	ForRequestID   string
	Reason         string
	ReleasedBlocks int
}

// StepPlan is the deterministic output of one scheduling iteration.
type StepPlan struct {
	Iteration       int64
	Items           []BatchItem
	Reservations    []KVReservation
	Preemptions     []Preemption
	Finished        []string
	UsedTokens      int
	UsedSeqs        int
	AllocatedBlocks int
	KVBlockCapacity int
}

// Empty reports whether the iteration contains no model work.
func (p StepPlan) Empty() bool {
	return len(p.Items) == 0
}

// RequestState is a read-only request snapshot.
type RequestState struct {
	ID                string
	Priority          int
	EffectivePriority int64
	ArrivalStep       int64
	State             State
	PromptTokens      int
	MaxNewTokens      int
	GeneratedTokens   int
	ContextTokens     int
	PrefillOffset     int
	PrefillRemaining  int
	KVTokens          int
	KVBlocks          int
	Preemptions       int
	WaitSteps         int64
	AdmittedStep      int64
	LastScheduledStep int64
}

// Stats contains cumulative scheduler counters.
type Stats struct {
	Iterations          int64
	Submitted           int64
	Finished            int64
	Preemptions         int64
	DecodeTokens        int64
	PrefillTokens       int64
	PeakAllocatedBlocks int
}

// Snapshot is a consistent view of the scheduler between iterations.
type Snapshot struct {
	Iteration       int64
	AllocatedBlocks int
	FreeBlocks      int
	Requests        []RequestState
	Stats           Stats
}

func blocksForTokens(tokens, blockSize int) int {
	if tokens <= 0 {
		return 0
	}
	blocks := tokens / blockSize
	if tokens%blockSize != 0 {
		blocks++
	}
	return blocks
}

func saturatingPriority(base int, boost int64) int64 {
	result := int64(base)
	if boost <= 0 {
		return result
	}
	if result > math.MaxInt64-boost {
		return math.MaxInt64
	}
	return result + boost
}
