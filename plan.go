package gcplan

import (
	"errors"
	"fmt"
)

// Validate checks the input contract documented on Input and Container.
func (in Input) Validate() error {
	if in.Capacity <= 0 {
		return errors.New("gcplan: input Capacity C must be a positive byte count")
	}
	if in.Budget < 0 {
		return errors.New("gcplan: input Budget B must be non-negative")
	}
	if len(in.Containers) > MaxContainers {
		return fmt.Errorf("gcplan: exhaustive subset search supports at most %d containers, got %d", MaxContainers, len(in.Containers))
	}
	for index, container := range in.Containers {
		var used int64
		for blockIndex, block := range container.Blocks {
			if block.Size <= 0 {
				return fmt.Errorf("gcplan: container %d block %d has non-positive size %d", index, blockIndex, block.Size)
			}
			if block.Size > in.Capacity {
				return fmt.Errorf("gcplan: container %d block %q size %d exceeds capacity %d", index, block.Fingerprint, block.Size, in.Capacity)
			}
			used += block.Size
			if used > in.Capacity {
				return fmt.Errorf("gcplan: container %d block sizes sum to %d, exceeding capacity %d", index, used, in.Capacity)
			}
		}
	}
	return nil
}

type candidate struct {
	mask       int
	selected   []int
	writeBytes int64
	items      []Item
	packing    []PackedContainer
	net        int
}

// Solve enumerates every container subset and returns the plan that maximizes
// net released containers under the write budget, with the documented
// tie-breaks. It is deterministic and does not mutate the input.
func Solve(in Input) (*Plan, error) {
	if err := in.Validate(); err != nil {
		return nil, err
	}
	sizes, err := fingerprintSizes(in.Containers)
	if err != nil {
		return nil, err
	}
	live := in.Live
	if live == nil {
		live = map[string]struct{}{}
	}

	containerCount := len(in.Containers)
	totalSubsets := 1 << containerCount

	var best *candidate
	feasibleSubsets := 0
	for mask := 0; mask < totalSubsets; mask++ {
		candidatePlan, ok := evaluateSubset(mask, in, sizes, live)
		if !ok {
			continue
		}
		feasibleSubsets++
		if best == nil || candidatePlan.betterThan(best) {
			best = candidatePlan
		}
	}

	// The empty subset is always feasible (zero writes, zero new containers),
	// so best is never nil.
	if best == nil {
		best = &candidate{selected: []int{}, packing: []PackedContainer{}}
	}

	selected := append([]int(nil), best.selected...)
	if selected == nil {
		selected = []int{}
	}
	packing := best.packing
	if packing == nil {
		packing = []PackedContainer{}
	}

	return &Plan{
		Capacity:              in.Capacity,
		Budget:                in.Budget,
		Selected:              selected,
		NewContainers:         packing,
		SelectedCount:         len(selected),
		NewContainerCount:     len(packing),
		WriteBytes:            best.writeBytes,
		WriteFingerprintCount: len(best.items),
		NetReleased:           len(selected) - len(packing),
		FeasibleSubsets:       feasibleSubsets,
		TotalSubsets:          totalSubsets,
	}, nil
}

func fingerprintSizes(containers []Container) (map[string]int64, error) {
	sizes := make(map[string]int64)
	for containerIndex, container := range containers {
		for _, block := range container.Blocks {
			if previous, ok := sizes[block.Fingerprint]; ok && previous != block.Size {
				return nil, fmt.Errorf("gcplan: fingerprint %q in container %d has conflicting sizes %d and %d", block.Fingerprint, containerIndex, previous, block.Size)
			}
			sizes[block.Fingerprint] = block.Size
		}
	}
	return sizes, nil
}

// evaluateSubset builds the deduplicated write set for one bitmask and packs
// it exactly. It returns ok=false when the write bytes exceed Budget.
func evaluateSubset(mask int, in Input, sizes map[string]int64, live map[string]struct{}) (*candidate, bool) {
	containerCount := len(in.Containers)
	selected := make([]int, 0, containerCount)
	retained := make(map[string]struct{})

	for index := 0; index < containerCount; index++ {
		if mask&(1<<index) != 0 {
			selected = append(selected, index)
			continue
		}
		for _, block := range in.Containers[index].Blocks {
			retained[block.Fingerprint] = struct{}{}
		}
	}

	// Distinct live fingerprints in selected containers that are not already
	// held by an unselected retained container. Map insertion also collapses
	// duplicate copies inside the selected subset.
	writeSet := make(map[string]struct{})
	for _, containerIndex := range selected {
		for _, block := range in.Containers[containerIndex].Blocks {
			if _, isLive := live[block.Fingerprint]; !isLive {
				continue
			}
			if _, heldByRetained := retained[block.Fingerprint]; heldByRetained {
				continue
			}
			writeSet[block.Fingerprint] = struct{}{}
		}
	}

	items := make([]Item, 0, len(writeSet))
	var writeBytes int64
	for fingerprint := range writeSet {
		size := sizes[fingerprint]
		items = append(items, Item{Fingerprint: fingerprint, Size: size})
		writeBytes += size
	}

	if writeBytes > in.Budget {
		return nil, false
	}

	packing, err := ExactPack(items, in.Capacity)
	if err != nil {
		return nil, false
	}

	return &candidate{
		mask:       mask,
		selected:   selected,
		writeBytes: writeBytes,
		items:      items,
		packing:    packing,
		net:        len(selected) - len(packing),
	}, true
}

func (c *candidate) betterThan(other *candidate) bool {
	if c.net != other.net {
		return c.net > other.net
	}
	if c.writeBytes != other.writeBytes {
		return c.writeBytes < other.writeBytes
	}
	return lexicographicallySmallerInts(c.selected, other.selected)
}

// lexicographicallySmallerInts compares ascending index vectors with the usual
// dictionary order; a strict prefix is the smaller vector.
func lexicographicallySmallerInts(a, b []int) bool {
	common := len(a)
	if len(b) < common {
		common = len(b)
	}
	for index := 0; index < common; index++ {
		if a[index] != b[index] {
			return a[index] < b[index]
		}
	}
	return len(a) < len(b)
}

// CheckPlan validates the structural correctness and budget feasibility of a
// plan against its input: selected indices are sorted and in range, every
// required deduplicated fingerprint is packed exactly once, no new container
// overflows C, and all accounting fields agree. It does not re-prove global
// optimality; Solve provides that via exhaustive search.
func CheckPlan(in Input, plan *Plan) error {
	if plan == nil {
		return errors.New("gcplan: nil plan")
	}
	if err := in.Validate(); err != nil {
		return err
	}
	if plan.Capacity != in.Capacity || plan.Budget != in.Budget {
		return errors.New("gcplan: plan capacity/budget do not echo the input")
	}

	seenSelected := make(map[int]struct{})
	for position, index := range plan.Selected {
		if index < 0 || index >= len(in.Containers) {
			return fmt.Errorf("gcplan: selected index %d out of range", index)
		}
		if _, duplicate := seenSelected[index]; duplicate {
			return fmt.Errorf("gcplan: selected index %d repeated", index)
		}
		seenSelected[index] = struct{}{}
		if position > 0 && plan.Selected[position-1] >= index {
			return errors.New("gcplan: selected indices must be strictly increasing")
		}
	}

	sizes, err := fingerprintSizes(in.Containers)
	if err != nil {
		return err
	}
	live := in.Live
	if live == nil {
		live = map[string]struct{}{}
	}

	retained := make(map[string]struct{})
	for index := range in.Containers {
		selected := false
		for _, chosen := range plan.Selected {
			if chosen == index {
				selected = true
				break
			}
		}
		if selected {
			continue
		}
		for _, block := range in.Containers[index].Blocks {
			retained[block.Fingerprint] = struct{}{}
		}
	}

	required := make(map[string]int64)
	for _, containerIndex := range plan.Selected {
		for _, block := range in.Containers[containerIndex].Blocks {
			if _, isLive := live[block.Fingerprint]; !isLive {
				continue
			}
			if _, held := retained[block.Fingerprint]; held {
				continue
			}
			required[block.Fingerprint] = sizes[block.Fingerprint]
		}
	}

	written := make(map[string]int64)
	var totalWritten int64
	for containerIndex, packed := range plan.NewContainers {
		var used int64
		for _, block := range packed.Blocks {
			canonicalSize, known := sizes[block.Fingerprint]
			if !known {
				return fmt.Errorf("gcplan: packed fingerprint %q is not in the input", block.Fingerprint)
			}
			if block.Size != canonicalSize {
				return fmt.Errorf("gcplan: packed fingerprint %q has size %d, input size %d", block.Fingerprint, block.Size, canonicalSize)
			}
			if block.Size <= 0 || block.Size > in.Capacity {
				return fmt.Errorf("gcplan: packed block %q has invalid size %d", block.Fingerprint, block.Size)
			}
			if _, duplicate := written[block.Fingerprint]; duplicate {
				return fmt.Errorf("gcplan: fingerprint %q is written in multiple new containers", block.Fingerprint)
			}
			written[block.Fingerprint] = block.Size
			used += block.Size
			totalWritten += block.Size
		}
		if used > in.Capacity {
			return fmt.Errorf("gcplan: new container %d uses %d bytes, exceeding capacity %d", containerIndex, used, in.Capacity)
		}
		if packed.Used != used {
			return fmt.Errorf("gcplan: new container %d Used=%d but blocks sum to %d", containerIndex, packed.Used, used)
		}
	}

	if len(written) != len(required) {
		return fmt.Errorf("gcplan: plan writes %d distinct fingerprints but %d are required", len(written), len(required))
	}
	for fingerprint, size := range required {
		writtenSize, ok := written[fingerprint]
		if !ok {
			return fmt.Errorf("gcplan: required fingerprint %q is missing from the packing", fingerprint)
		}
		if writtenSize != size {
			return fmt.Errorf("gcplan: fingerprint %q written size %d differs from required %d", fingerprint, writtenSize, size)
		}
	}

	if totalWritten != plan.WriteBytes {
		return fmt.Errorf("gcplan: Plan.WriteBytes=%d but packed blocks sum to %d", plan.WriteBytes, totalWritten)
	}
	if totalWritten > in.Budget {
		return fmt.Errorf("gcplan: write bytes %d exceed budget %d", totalWritten, in.Budget)
	}
	if plan.SelectedCount != len(plan.Selected) {
		return errors.New("gcplan: SelectedCount does not match Selected length")
	}
	if plan.NewContainerCount != len(plan.NewContainers) {
		return errors.New("gcplan: NewContainerCount does not match NewContainers length")
	}
	if plan.NetReleased != len(plan.Selected)-len(plan.NewContainers) {
		return errors.New("gcplan: NetReleased does not match selected/new counts")
	}
	return nil
}
