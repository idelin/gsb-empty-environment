package gcplan

import (
	"errors"
	"fmt"
	"sort"
	"strconv"
	"strings"
)

// Item is one distinct live fingerprint that must be written into a new
// container. The planner feeds the deduplicated write set to the packer.
type Item struct {
	Fingerprint string
	Size        int64
}

// PackedContainer is one new physical container in a repacking plan.
type PackedContainer struct {
	// Blocks are the fingerprints assigned to this container, in descending
	// size order within the packing search order.
	Blocks []Block `json:"blocks"`
	// Used is the sum of Block.Size and is <= the packing capacity.
	Used int64 `json:"used_bytes"`
}

// ExactPack solves the fixed-capacity one-dimensional bin-packing problem
// exactly: it returns a packing of items into the minimum possible number of
// containers of capacity. Equal-sized/equivalent bins are symmetry-pruned and
// failed states are memoized, so the search remains exhaustive while being
// fast for the small instances produced by the <=10-container contract.
//
// Every item must have a positive size no larger than capacity. Items with
// duplicate fingerprints are treated as separate items by this low-level
// helper; callers that plan deduplicated writes must pass one Item per
// distinct fingerprint.
func ExactPack(items []Item, capacity int64) ([]PackedContainer, error) {
	if capacity <= 0 {
		return nil, errors.New("gcplan: packing capacity must be positive")
	}
	if len(items) == 0 {
		return []PackedContainer{}, nil
	}

	ordered := append([]Item(nil), items...)
	sort.SliceStable(ordered, func(i, j int) bool {
		if ordered[i].Size != ordered[j].Size {
			return ordered[i].Size > ordered[j].Size
		}
		return ordered[i].Fingerprint < ordered[j].Fingerprint
	})

	var total int64
	for _, item := range ordered {
		if item.Size <= 0 {
			return nil, fmt.Errorf("gcplan: item %q has non-positive size %d", item.Fingerprint, item.Size)
		}
		if item.Size > capacity {
			return nil, fmt.Errorf("gcplan: item %q size %d exceeds container capacity %d", item.Fingerprint, item.Size, capacity)
		}
		total += item.Size
	}

	lowerBound := (total + capacity - 1) / capacity
	// Generalized counting lower bound: for threshold C/m, every bin holds at
	// most m-1 items larger than C/m (m such items would exceed capacity).
	for m := 2; m <= 10; m++ {
		var large int64
		threshold := capacity / int64(m)
		for _, item := range ordered {
			if item.Size > threshold {
				large++
			}
		}
		if bound := (large + int64(m-2)) / int64(m-1); bound > lowerBound {
			lowerBound = bound
		}
	}

	ffdAssignment := firstFitDecreasing(ordered, capacity)
	ffdBins := assignmentBinCount(ffdAssignment)

	// When a simple lower bound already matches the FFD count, FFD is optimal.
	if int(lowerBound) == ffdBins {
		return buildPacking(ordered, ffdAssignment), nil
	}

	for limit := int(lowerBound); limit < ffdBins; limit++ {
		if assignment, ok := packWithin(ordered, capacity, limit); ok {
			return buildPacking(ordered, assignment), nil
		}
	}

	// FFD is always a feasible packing; the iterative search above cannot
	// exhaust all limits without finding a feasible assignment.
	return buildPacking(ordered, ffdAssignment), nil
}

// firstFitDecreasing assigns each item (already sorted descending) to the
// first open bin with enough residual capacity, opening a new bin otherwise.
// It returns the bin index of every item in input order.
func firstFitDecreasing(items []Item, capacity int64) []int {
	loads := make([]int64, 0, len(items))
	assignment := make([]int, len(items))
	for position, item := range items {
		placed := false
		for bin, load := range loads {
			if load+item.Size <= capacity {
				loads[bin] += item.Size
				assignment[position] = bin
				placed = true
				break
			}
		}
		if !placed {
			assignment[position] = len(loads)
			loads = append(loads, item.Size)
		}
	}
	return assignment
}

func assignmentBinCount(assignment []int) int {
	bins := 0
	for _, bin := range assignment {
		if bin+1 > bins {
			bins = bin + 1
		}
	}
	return bins
}

// packWithin runs an exhaustive DFS that assigns every item to at most limit
// bins. It returns the item->bin assignment on success. Bins with equal
// current loads are symmetric, and failed (position, load-multiset) states are
// memoized.
func packWithin(items []Item, capacity int64, limit int) ([]int, bool) {
	count := len(items)
	remaining := make([]int64, count+1)
	for position := count - 1; position >= 0; position-- {
		remaining[position] = remaining[position+1] + items[position].Size
	}

	loads := make([]int64, 0, limit)
	assignment := make([]int, count)
	failed := make(map[string]struct{})

	var search func(position int) bool
	search = func(position int) bool {
		if position == count {
			return true
		}

		var assignedLoad int64
		for _, load := range loads {
			assignedLoad += load
		}
		if remaining[position] > int64(limit)*capacity-assignedLoad {
			return false
		}

		key := packingStateKey(position, loads)
		if _, seen := failed[key]; seen {
			return false
		}

		size := items[position].Size

		// Place into an already opened bin. Branch on the tightest fitting bin
		// first (best-fit) so feasible tight packings are found early; branch
		// order never affects completeness. Equal-load bins are interchangeable
		// for all remaining decisions, so only one representative per load is
		// branched on.
		candidates := make([]int, 0, len(loads))
		for bin, load := range loads {
			if load+size <= capacity {
				candidates = append(candidates, bin)
			}
		}
		sort.Slice(candidates, func(i, j int) bool {
			return loads[candidates[i]] > loads[candidates[j]]
		})
		triedLoads := make(map[int64]struct{})
		for _, bin := range candidates {
			load := loads[bin]
			if _, duplicate := triedLoads[load]; duplicate {
				continue
			}
			triedLoads[load] = struct{}{}

			loads[bin] += size
			assignment[position] = bin
			if search(position + 1) {
				return true
			}
			loads[bin] -= size
		}

		// Open one new bin. All empty new bins are symmetric, so a single
		// branch is enough.
		if len(loads) < limit {
			loads = append(loads, size)
			assignment[position] = len(loads) - 1
			if search(position + 1) {
				return true
			}
			loads = loads[:len(loads)-1]
		}

		failed[key] = struct{}{}
		return false
	}

	if search(0) {
		return assignment, true
	}
	return nil, false
}

func packingStateKey(position int, loads []int64) string {
	canonical := append([]int64(nil), loads...)
	sort.Slice(canonical, func(i, j int) bool { return canonical[i] < canonical[j] })
	var key strings.Builder
	key.WriteString(strconv.Itoa(position))
	key.WriteByte('|')
	for index, load := range canonical {
		if index > 0 {
			key.WriteByte(',')
		}
		key.WriteString(strconv.FormatInt(load, 10))
	}
	return key.String()
}

func buildPacking(items []Item, assignment []int) []PackedContainer {
	if len(items) == 0 {
		return []PackedContainer{}
	}
	bins := make([]PackedContainer, assignmentBinCount(assignment))
	loads := make([]int64, len(bins))
	for position, item := range items {
		bin := assignment[position]
		bins[bin].Blocks = append(bins[bin].Blocks, Block{
			Fingerprint: item.Fingerprint,
			Size:        item.Size,
		})
		loads[bin] += item.Size
	}
	for bin := range bins {
		bins[bin].Used = loads[bin]
	}
	return bins
}
