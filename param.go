package zero3

import (
	"fmt"
	"math"
)

// Shard is a contiguous half-open range [Start, End) of a parameter owned by
// Rank.
type Shard struct {
	Rank  int
	Start int
	End   int
	Numel int
}

func (s Shard) String() string {
	return fmt.Sprintf("rank %d [%d:%d)", s.Rank, s.Start, s.End)
}

// Partition divides numel elements over dp ranks as evenly as possible.  The
// first numel%dp ranks receive one extra element.  The returned ranges cover
// every element exactly once.
func Partition(numel, dp int) []Shard {
	if dp <= 0 {
		dp = 1
	}
	if numel < 0 {
		numel = 0
	}
	shards := make([]Shard, dp)
	base := numel / dp
	extra := numel % dp
	start := 0
	for rank := 0; rank < dp; rank++ {
		n := base
		if rank < extra {
			n++
		}
		shards[rank] = Shard{Rank: rank, Start: start, End: start + n, Numel: n}
		start += n
	}
	return shards
}

// ParamSpec is the declarative description used when constructing engines and
// gradient managers.
type ParamSpec struct {
	Name  string
	Numel int
}

// ParameterSpec is an alias for ParamSpec.
type ParameterSpec = ParamSpec

// Parameter is the runtime handle for one model parameter.  Fields are
// exported for observability; callers must not mutate lifecycle fields.
type Parameter struct {
	Name  string
	Numel int

	State ParamState

	// OwnerShards maps every data-parallel rank to the contiguous shard it
	// owns.  LocalShard is the entry for this engine's rank.
	OwnerShards []Shard
	LocalShard  Shard
	OwnerRank   int

	// ActiveSubModuleCount counts modules currently consuming the full
	// parameter.  A positive value pins the parameter.
	ActiveSubModuleCount int

	// PrefetchRefCount is one when a look-ahead reservation holds the full
	// parameter.  It is independent of ActiveSubModuleCount so callers can
	// observe module references precisely.
	PrefetchRefCount int

	// ReuseDistance is the scheduler distance to the next use in the current
	// phase.  It is MaxInt when the parameter is not scheduled again.
	ReuseDistance int

	LastUseSeq      int
	LastUseStep     int
	LastForwardSeq  int
	LastBackwardSeq int

	GatherCount   int
	ReleaseCount  int
	EvictionCount int
	GradientAdds  int
	GradReady     bool
}

// NewParameter constructs a partitioned parameter handle.
func NewParameter(name string, numel, dp int) *Parameter {
	if dp <= 0 {
		dp = 1
	}
	shards := Partition(numel, dp)
	local := Shard{Rank: 0}
	if len(shards) > 0 {
		local = shards[0]
	}
	return &Parameter{
		Name:          name,
		Numel:         numel,
		State:         NOT_AVAILABLE,
		OwnerShards:   shards,
		LocalShard:    local,
		OwnerRank:     local.Rank,
		ReuseDistance: math.MaxInt,
		LastUseSeq:    -1,
	}
}

// ActiveRefs returns the module reference count.
func (p *Parameter) ActiveRefs() int { return p.ActiveSubModuleCount }

// IsActive reports whether at least one module currently references the full
// parameter.
func (p *Parameter) IsActive() bool { return p.ActiveSubModuleCount > 0 }

// IsPrefetched reports whether a look-ahead reservation is held.
func (p *Parameter) IsPrefetched() bool { return p.PrefetchRefCount > 0 }

// IsProtected reports whether lifecycle code must never evict the parameter.
// INFLIGHT and active parameters are protected; an idle AVAILABLE parameter
// with only a prefetch reservation may still be evicted under strict budget
// pressure.
func (p *Parameter) IsProtected() bool {
	return p.State == INFLIGHT || p.ActiveSubModuleCount > 0
}

// ShardFor returns the owner shard for rank.
func (p *Parameter) ShardFor(rank int) (Shard, bool) {
	if rank < 0 || rank >= len(p.OwnerShards) {
		return Shard{}, false
	}
	return p.OwnerShards[rank], true
}

// ShardNumel returns the owned element count for rank.
func (p *Parameter) ShardNumel(rank int) int {
	if shard, ok := p.ShardFor(rank); ok {
		return shard.Numel
	}
	return 0
}

// FullSize returns the number of full-parameter elements represented by the
// handle.
func (p *Parameter) FullSize() int { return p.Numel }
