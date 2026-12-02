package gcplan_test

import (
	"math/rand"
	"testing"

	gcplan "prescreen.local/ps-894697aae3"
)

func equalInts(a, b []int) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

// ---- Independent exhaustive reference -------------------------------------

// bruteMinBins is a deliberately simple, fully exhaustive exact bin-packing
// reference: it tries every bin count k and every assignment of items to k
// labeled bins. It is independent of the symmetry-pruned DFS in pack.go.
func bruteMinBins(items []gcplan.Item, capacity int64) int {
	if len(items) == 0 {
		return 0
	}
	for _, item := range items {
		if item.Size > capacity {
			return -1
		}
	}
	count := len(items)
	for bins := 1; bins <= count; bins++ {
		loads := make([]int64, bins)
		var assign func(position int) bool
		assign = func(position int) bool {
			if position == count {
				return true
			}
			for bin := 0; bin < bins; bin++ {
				if loads[bin]+items[position].Size <= capacity {
					loads[bin] += items[position].Size
					if assign(position + 1) {
						return true
					}
					loads[bin] -= items[position].Size
				}
			}
			return false
		}
		if assign(0) {
			return bins
		}
	}
	return -1
}

type referenceAnswer struct {
	selected   []int
	writeBytes int64
	newBins    int
	net        int
}

type referenceKey struct {
	net        int
	writeBytes int64
	selected   []int
}

func keyBetter(candidate, best referenceKey) bool {
	if candidate.net != best.net {
		return candidate.net > best.net
	}
	if candidate.writeBytes != best.writeBytes {
		return candidate.writeBytes < best.writeBytes
	}
	return lexLessInts(candidate.selected, best.selected)
}

func lexLessInts(a, b []int) bool {
	common := len(a)
	if len(b) < common {
		common = len(b)
	}
	for i := 0; i < common; i++ {
		if a[i] != b[i] {
			return a[i] < b[i]
		}
	}
	return len(a) < len(b)
}

// referenceSolve re-derives the optimal plan with a straightforward full
// subset enumeration and the brute-force packer above.
func referenceSolve(in gcplan.Input) referenceAnswer {
	n := len(in.Containers)
	sizes := make(map[string]int64)
	for _, container := range in.Containers {
		for _, block := range container.Blocks {
			sizes[block.Fingerprint] = block.Size
		}
	}

	best := referenceKey{net: 0, writeBytes: 0, selected: []int{}}
	bestBins := 0

	for mask := 0; mask < 1<<n; mask++ {
		var selected []int
		retained := make(map[string]bool)
		for i := 0; i < n; i++ {
			if mask&(1<<i) != 0 {
				selected = append(selected, i)
			} else {
				for _, block := range in.Containers[i].Blocks {
					retained[block.Fingerprint] = true
				}
			}
		}

		writeItems := make(map[string]gcplan.Item)
		var writeBytes int64
		for _, i := range selected {
			for _, block := range in.Containers[i].Blocks {
				if _, live := in.Live[block.Fingerprint]; !live {
					continue
				}
				if retained[block.Fingerprint] {
					continue
				}
				if _, duplicate := writeItems[block.Fingerprint]; duplicate {
					continue
				}
				writeItems[block.Fingerprint] = gcplan.Item{
					Fingerprint: block.Fingerprint,
					Size:        block.Size,
				}
				writeBytes += block.Size
			}
		}
		if writeBytes > in.Budget {
			continue
		}

		items := make([]gcplan.Item, 0, len(writeItems))
		for _, item := range writeItems {
			items = append(items, item)
		}
		bins := bruteMinBins(items, in.Capacity)
		net := len(selected) - bins
		key := referenceKey{net: net, writeBytes: writeBytes, selected: selected}
		if keyBetter(key, best) {
			best = key
			bestBins = bins
		}
	}

	return referenceAnswer{
		selected:   append([]int(nil), best.selected...),
		writeBytes: best.writeBytes,
		newBins:    bestBins,
		net:        best.net,
	}
}

// validatePackingStructure checks that every item is packed exactly once and
// no container exceeds capacity.
func validatePackingStructure(t *testing.T, items []gcplan.Item, capacity int64, bins []gcplan.PackedContainer) {
	t.Helper()
	expected := make(map[string]int64, len(items))
	for _, item := range items {
		expected[item.Fingerprint] = item.Size
	}
	seen := make(map[string]int64)
	for index, packed := range bins {
		var used int64
		for _, block := range packed.Blocks {
			used += block.Size
			seen[block.Fingerprint] += block.Size
		}
		if used > capacity {
			t.Fatalf("packed container %d uses %d > capacity %d", index, used, capacity)
		}
		if packed.Used != used {
			t.Fatalf("packed container %d Used=%d but summed %d", index, packed.Used, used)
		}
	}
	if len(seen) != len(expected) {
		t.Fatalf("packed fingerprints=%d expected=%d", len(seen), len(expected))
	}
	for fingerprint, size := range expected {
		if seen[fingerprint] != size {
			t.Fatalf("fingerprint %q packed bytes=%d expected=%d", fingerprint, seen[fingerprint], size)
		}
	}
}

func randomInput(r *rand.Rand) gcplan.Input {
	const capacity int64 = 100
	fingerprints := []string{"f0", "f1", "f2", "f3", "f4", "f5"}
	// A fingerprint is content-addressed: its size is fixed across containers.
	fingerprintSize := make(map[string]int64, len(fingerprints))
	for _, fingerprint := range fingerprints {
		fingerprintSize[fingerprint] = int64(10 * (1 + r.Intn(4))) // 10/20/30/40
	}
	containerCount := r.Intn(7) // 0..6, well within the <=10 contract
	containers := make([]gcplan.Container, containerCount)
	for i := range containers {
		var blocks []gcplan.Block
		used := int64(0)
		blockCount := r.Intn(5) // 0..4 blocks per container
		for range blockCount {
			fingerprint := fingerprints[r.Intn(len(fingerprints))]
			size := fingerprintSize[fingerprint]
			if used+size > capacity {
				break // preserve the container sum <= C invariant
			}
			blocks = append(blocks, gcplan.Block{Fingerprint: fingerprint, Size: size})
			used += size
		}
		containers[i] = gcplan.Container{Blocks: blocks}
	}

	live := make(map[string]struct{})
	if r.Intn(3) == 0 {
		for _, fingerprint := range fingerprints {
			live[fingerprint] = struct{}{}
		}
	} else {
		for _, fingerprint := range fingerprints {
			if r.Intn(2) == 0 {
				live[fingerprint] = struct{}{}
			}
		}
	}

	return gcplan.Input{
		Capacity:   capacity,
		Budget:     int64(r.Intn(240)), // 0..239
		Containers: containers,
		Live:       live,
	}
}

// TestExactPack_RandomAgainstBrute cross-checks the production packer against
// the exhaustive assignment reference on many small instances.
func TestExactPack_RandomAgainstBrute(t *testing.T) {
	r := rand.New(rand.NewSource(20261203))
	for iteration := 0; iteration < 500; iteration++ {
		itemCount := r.Intn(9) // 0..8 distinct items
		items := make([]gcplan.Item, itemCount)
		for i := range items {
			items[i] = gcplan.Item{
				Fingerprint: string(rune('a' + i)),
				Size:        int64(10 * (1 + r.Intn(10))), // 10..100
			}
		}
		const capacity int64 = 100
		got, err := gcplan.ExactPack(items, capacity)
		if err != nil {
			t.Fatalf("iteration %d: ExactPack error: %v", iteration, err)
		}
		wantBins := bruteMinBins(items, capacity)
		if len(got) != wantBins {
			t.Fatalf("iteration %d: packer bins=%d brute=%d items=%+v", iteration, len(got), wantBins, items)
		}
		validatePackingStructure(t, items, capacity, got)
	}
}

// TestSolve_ExhaustiveCrossCheck runs the full planner on deterministic
// random inputs and compares every decision with the independent exhaustive
// subset + brute packing reference, plus structural plan validation.
func TestSolve_ExhaustiveCrossCheck(t *testing.T) {
	r := rand.New(rand.NewSource(894697))
	for iteration := 0; iteration < 400; iteration++ {
		input := randomInput(r)

		plan, err := gcplan.Solve(input)
		if err != nil {
			t.Fatalf("iteration %d: Solve error: %v input=%+v", iteration, err, input)
		}
		if err := gcplan.CheckPlan(input, plan); err != nil {
			t.Fatalf("iteration %d: CheckPlan failed: %v\nplan=%+v", iteration, err, plan)
		}

		want := referenceSolve(input)
		if !equalInts(plan.Selected, want.selected) {
			t.Fatalf("iteration %d: selected mismatch: got %v want %v\ninput=%+v", iteration, plan.Selected, want.selected, input)
		}
		if plan.WriteBytes != want.writeBytes {
			t.Fatalf("iteration %d: write bytes mismatch: got %d want %d", iteration, plan.WriteBytes, want.writeBytes)
		}
		if plan.NewContainerCount != want.newBins {
			t.Fatalf("iteration %d: new bins mismatch: got %d want %d", iteration, plan.NewContainerCount, want.newBins)
		}
		if plan.NetReleased != want.net {
			t.Fatalf("iteration %d: net release mismatch: got %d want %d", iteration, plan.NetReleased, want.net)
		}
		if plan.NetReleased != len(plan.Selected)-len(plan.NewContainers) {
			t.Fatalf("iteration %d: inconsistent net accounting", iteration)
		}
		if plan.WriteBytes > input.Budget {
			t.Fatalf("iteration %d: budget violated", iteration)
		}
	}
}

// TestSolve_TenContainersExhaustiveCrossCheck exercises the contract maximum
// of 10 containers (1024 subsets) against the independent reference.
func TestSolve_TenContainersExhaustiveCrossCheck(t *testing.T) {
	r := rand.New(rand.NewSource(1010))
	for iteration := 0; iteration < 25; iteration++ {
		const capacity int64 = 100
		fingerprints := []string{"a", "b", "c", "d", "e", "f", "g", "h"}
		fingerprintSize := make(map[string]int64, len(fingerprints))
		for _, fingerprint := range fingerprints {
			fingerprintSize[fingerprint] = int64(10 * (1 + r.Intn(3))) // 10/20/30
		}

		live := make(map[string]struct{})
		for _, fingerprint := range fingerprints {
			if r.Intn(2) == 0 {
				live[fingerprint] = struct{}{}
			}
		}

		containers := make([]gcplan.Container, gcplan.MaxContainers)
		for i := range containers {
			var blocks []gcplan.Block
			used := int64(0)
			for range r.Intn(4) { // 0..3 blocks per container
				fingerprint := fingerprints[r.Intn(len(fingerprints))]
				size := fingerprintSize[fingerprint]
				if used+size > capacity {
					break
				}
				blocks = append(blocks, gcplan.Block{Fingerprint: fingerprint, Size: size})
				used += size
			}
			containers[i] = gcplan.Container{Blocks: blocks}
		}

		input := gcplan.Input{
			Capacity:   capacity,
			Budget:     int64(r.Intn(300)),
			Containers: containers,
			Live:       live,
		}

		plan, err := gcplan.Solve(input)
		if err != nil {
			t.Fatalf("iteration %d: Solve error: %v", iteration, err)
		}
		if err := gcplan.CheckPlan(input, plan); err != nil {
			t.Fatalf("iteration %d: CheckPlan failed: %v", iteration, err)
		}
		want := referenceSolve(input)
		if !equalInts(plan.Selected, want.selected) {
			t.Fatalf("iteration %d: selected got %v want %v", iteration, plan.Selected, want.selected)
		}
		if plan.WriteBytes != want.writeBytes || plan.NewContainerCount != want.newBins || plan.NetReleased != want.net {
			t.Fatalf("iteration %d: got w=%d bins=%d net=%d; want w=%d bins=%d net=%d",
				iteration, plan.WriteBytes, plan.NewContainerCount, plan.NetReleased,
				want.writeBytes, want.newBins, want.net)
		}
		if plan.TotalSubsets != 1<<gcplan.MaxContainers || plan.FeasibleSubsets > plan.TotalSubsets {
			t.Fatalf("iteration %d: subset counters wrong: %+v", iteration, plan)
		}
	}
}
