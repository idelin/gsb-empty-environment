package gcplan

// MaxContainers is the contract upper bound on the number of input containers.
// The planner evaluates all 2^len(Containers) subsets, so the bound keeps the
// exhaustive search bounded.
const MaxContainers = 10

// Block is one variable-length data block stored in a physical container.
// Blocks are identified by a content fingerprint; equal fingerprints denote
// the same deduplicated content and therefore have equal sizes.
type Block struct {
	// Fingerprint is the content-addressed identity of the block.
	Fingerprint string `json:"fingerprint"`
	// Size is the block length in bytes.
	Size int64 `json:"size_bytes"`
}

// Container is one fixed-capacity physical container holding blocks. The sum
// of the sizes of its blocks is guaranteed (and validated) to be at most the
// input capacity C.
type Container struct {
	Blocks []Block `json:"blocks"`
}

// Input is the scheduler view of one GC round.
type Input struct {
	// Capacity C is the fixed byte capacity of every physical container.
	Capacity int64 `json:"capacity"`

	// Budget B is the maximum total bytes allowed to be newly written into
	// repacked containers. Only the deduplicated live blocks that are not
	// already held by a retained unselected container count toward B.
	Budget int64 `json:"budget"`

	// Containers are the existing physical containers. Their slice positions are
	// the zero-based container numbers used in the lexicographic tie-break.
	Containers []Container `json:"containers"`

	// Live is the union of fingerprints referenced by all surviving snapshots.
	// A nil map is treated as an empty live set (every block is garbage).
	Live map[string]struct{} `json:"-"`
}

// Plan is the optimal GC plan computed by Solve.
type Plan struct {
	// Capacity is the echoed container capacity C.
	Capacity int64 `json:"capacity"`

	// Budget is the echoed write budget B.
	Budget int64 `json:"budget"`

	// Selected are the zero-based indices of old containers to reclaim, in
	// strictly increasing order. It is an empty non-nil slice when the optimal
	// choice is to run no GC (no positive net release).
	Selected []int `json:"selected_containers"`

	// NewContainers is the exact minimum-bin packing of the fingerprints that
	// must be newly written. It is empty (non-nil) when nothing needs rewriting.
	NewContainers []PackedContainer `json:"new_containers"`

	// SelectedCount is len(Selected).
	SelectedCount int `json:"selected_count"`

	// NewContainerCount is len(NewContainers).
	NewContainerCount int `json:"new_container_count"`

	// WriteBytes is the deduplicated total of bytes newly written; it is <=
	// Budget for every returned plan.
	WriteBytes int64 `json:"write_bytes"`

	// WriteFingerprintCount is the number of distinct fingerprints written
	// exactly once into NewContainers.
	WriteFingerprintCount int `json:"write_fingerprint_count"`

	// NetReleased is SelectedCount - NewContainerCount, the net number of
	// physical containers freed by the plan.
	NetReleased int `json:"net_released_containers"`

	// FeasibleSubsets is the number of subsets whose write bytes fit Budget.
	FeasibleSubsets int `json:"feasible_subsets"`

	// TotalSubsets is 2^len(Containers).
	TotalSubsets int `json:"total_subsets"`
}

// LiveSet builds the live-fingerprint set from a fingerprint list.
func LiveSet(fingerprints ...string) map[string]struct{} {
	set := make(map[string]struct{}, len(fingerprints))
	for _, fingerprint := range fingerprints {
		set[fingerprint] = struct{}{}
	}
	return set
}
