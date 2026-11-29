package pagedattention

import (
	"errors"
	"fmt"
)

type TokenID int32

type BlockID int

const NoBlock BlockID = -1

type BlockHash [32]byte

type Device uint8

const (
	DeviceGPU Device = iota
	DeviceCPU
)

func (d Device) String() string {
	if d == DeviceCPU {
		return "cpu"
	}
	return "gpu"
}

type CopyKind uint8

const (
	CopyGPUToGPU CopyKind = iota
	CopyGPUToCPU
	CopyCPUToGPU
)

type CopyOp struct {
	Kind      CopyKind
	SrcDevice Device
	DstDevice Device
	Src       BlockID
	Dst       BlockID
	Tokens    int
}

type PreemptionMode uint8

const (
	PreemptSwap PreemptionMode = iota
	PreemptRecompute
)

func (m PreemptionMode) String() string {
	switch m {
	case PreemptRecompute:
		return "recompute"
	default:
		return "swap"
	}
}

type Config struct {
	BlockSize           int
	NumGPUBlocks        int
	NumCPUBlocks        int
	MaxNumBatchedTokens int
	PreemptionMode      PreemptionMode
}

func DefaultConfig() Config {
	return Config{
		BlockSize:           16,
		NumGPUBlocks:        256,
		NumCPUBlocks:        256,
		MaxNumBatchedTokens: 2048,
		PreemptionMode:      PreemptSwap,
	}
}

func (c Config) Validate() error {
	if c.BlockSize <= 0 {
		return fmt.Errorf("%w: block_size must be positive", ErrInvalidConfig)
	}
	if c.NumGPUBlocks <= 0 {
		return fmt.Errorf("%w: num_gpu_blocks must be positive", ErrInvalidConfig)
	}
	if c.NumCPUBlocks < 0 {
		return fmt.Errorf("%w: num_cpu_blocks cannot be negative", ErrInvalidConfig)
	}
	if c.MaxNumBatchedTokens <= 0 {
		return fmt.Errorf("%w: max_num_batched_tokens must be positive", ErrInvalidConfig)
	}
	if c.PreemptionMode != PreemptSwap && c.PreemptionMode != PreemptRecompute {
		return fmt.Errorf("%w: unknown preemption mode", ErrInvalidConfig)
	}
	return nil
}

var (
	ErrInvalidConfig      = errors.New("pagedattention: invalid configuration")
	ErrCapacityExceeded   = errors.New("pagedattention: capacity exceeded")
	ErrSequenceTooLarge   = errors.New("pagedattention: sequence exceeds total gpu block capacity")
	ErrGroupTooLarge      = errors.New("pagedattention: sequence group exceeds total gpu block capacity")
	ErrSwapCapacity       = errors.New("pagedattention: cpu swap pool exhausted")
	ErrInvalidBlockTable  = errors.New("pagedattention: invalid block table")
	ErrTableSwapped       = errors.New("pagedattention: block table is swapped out")
	ErrTableNotSwapped    = errors.New("pagedattention: block table is not swapped out")
	ErrNonEmptyBlockTable = errors.New("pagedattention: prefix attach requires an empty block table")
)

type PoolStats struct {
	Total      int
	Allocated  int
	Free       int
	Evictable  int
	PrefixKeys int
}

func (s PoolStats) Check() error {
	if s.Allocated+s.Free+s.Evictable != s.Total {
		return fmt.Errorf("%w: allocated=%d free=%d evictable=%d total=%d",
			ErrInvalidBlockTable, s.Allocated, s.Free, s.Evictable, s.Total)
	}
	return nil
}

type Stats struct {
	GPU       PoolStats
	CPU       PoolStats
	Steps     uint64
	Waiting   int
	Running   int
	Swapped   int
	Finished  int
	PrefixLen int
}

type PrefixMatch struct {
	NumTokens int
	Blocks    []BlockID
	Hashes    []BlockHash
}

type Request struct {
	ID           string
	Prompt       []TokenID
	NumBeams     int
	MaxNewTokens int
	Priority     int
	ForcedTokens [][]TokenID
}

type GroupStatus uint8

const (
	GroupWaiting GroupStatus = iota
	GroupRunning
	GroupSwapped
	GroupFinished
)

func (s GroupStatus) String() string {
	switch s {
	case GroupRunning:
		return "running"
	case GroupSwapped:
		return "swapped"
	case GroupFinished:
		return "finished"
	default:
		return "waiting"
	}
}

type PrefillWork struct {
	Group        *SequenceGroup
	Sequence     *Sequence
	Start        int
	End          int
	Tokens       []TokenID
	CachedTokens int
}

type DecodeWork struct {
	Group       *SequenceGroup
	Sequence    *Sequence
	Token       TokenID
	OutputIndex int
}

type Preemption struct {
	Group         *SequenceGroup
	Mode          PreemptionMode
	Reason        string
	GPUFreed      int
	CPUSwapBlocks int
}

type Batch struct {
	Step             uint64
	NumBatchedTokens int
	NumCachedTokens  int
	Prefill          []PrefillWork
	Decode           []DecodeWork
	Preemptions      []Preemption
	SwapIns          []*SequenceGroup
	Finished         []*SequenceGroup
	CopyOps          []CopyOp
	GPU              PoolStats
	CPU              PoolStats
}

type OutOfMemoryError struct {
	Device    Device
	Need      int
	Free      int
	Evictable int
	Total     int
}

func (e *OutOfMemoryError) Error() string {
	return fmt.Sprintf("pagedattention: %s out of memory: need=%d free=%d evictable=%d total=%d",
		e.Device, e.Need, e.Free, e.Evictable, e.Total)
}

func (e *OutOfMemoryError) Is(target error) bool {
	if target == ErrCapacityExceeded {
		return true
	}
	return target == ErrSwapCapacity && e.Device == DeviceCPU
}

func blocksFor(tokens, blockSize int) int {
	if tokens <= 0 {
		return 0
	}
	return (tokens + blockSize - 1) / blockSize
}
