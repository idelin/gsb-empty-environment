package gcplan_test

import (
	"fmt"
	"reflect"
	"testing"

	gcplan "prescreen.local/ps-894697aae3"
)

func block(fingerprint string, size int64) gcplan.Block {
	return gcplan.Block{Fingerprint: fingerprint, Size: size}
}

func container(blocks ...gcplan.Block) gcplan.Container {
	return gcplan.Container{Blocks: blocks}
}

func fingerprintSet(bins []gcplan.PackedContainer) map[string]int64 {
	result := make(map[string]int64)
	for _, packed := range bins {
		for _, b := range packed.Blocks {
			result[b.Fingerprint] = b.Size
		}
	}
	return result
}

func TestExactPack_KnownOptima(t *testing.T) {
	cases := []struct {
		name     string
		capacity int64
		items    []gcplan.Item
		wantBins int
	}{
		{name: "empty", capacity: 100, items: nil, wantBins: 0},
		{name: "single", capacity: 100, items: []gcplan.Item{{Fingerprint: "a", Size: 70}}, wantBins: 1},
		{name: "paired", capacity: 100, items: []gcplan.Item{
			{Fingerprint: "a", Size: 60}, {Fingerprint: "b", Size: 60},
			{Fingerprint: "c", Size: 40}, {Fingerprint: "d", Size: 40},
		}, wantBins: 2},
		{name: "three halves", capacity: 100, items: []gcplan.Item{
			{Fingerprint: "a", Size: 50}, {Fingerprint: "b", Size: 50}, {Fingerprint: "c", Size: 50},
		}, wantBins: 2},
		{name: "three over half", capacity: 100, items: []gcplan.Item{
			{Fingerprint: "a", Size: 60}, {Fingerprint: "b", Size: 60}, {Fingerprint: "c", Size: 60},
		}, wantBins: 3},
		{name: "four thirds", capacity: 100, items: []gcplan.Item{
			{Fingerprint: "a", Size: 30}, {Fingerprint: "b", Size: 30},
			{Fingerprint: "c", Size: 30}, {Fingerprint: "d", Size: 30},
		}, wantBins: 2},
		{name: "tight partition", capacity: 10, items: []gcplan.Item{
			{Fingerprint: "a", Size: 6}, {Fingerprint: "b", Size: 4},
			{Fingerprint: "c", Size: 5}, {Fingerprint: "d", Size: 5},
		}, wantBins: 2},
	}

	for _, tc := range cases {
		t.Run(tc.name, func(t *testing.T) {
			got, err := gcplan.ExactPack(tc.items, tc.capacity)
			if err != nil {
				t.Fatalf("ExactPack returned error: %v", err)
			}
			if len(got) != tc.wantBins {
				t.Fatalf("bins=%d, want %d; packing=%+v", len(got), tc.wantBins, got)
			}
			validatePackingStructure(t, tc.items, tc.capacity, got)
		})
	}
}

// Scenario 1: every live fingerprint of a selected container is already held
// by an unselected retained container, so the old container is released with
// zero write bytes and zero new containers.
func TestScenario1_ZeroWriteReleaseViaRetainedContainer(t *testing.T) {
	input := gcplan.Input{
		Capacity: 100,
		Budget:   0, // zero I/O budget: only zero-write releases are feasible
		Live:     gcplan.LiveSet("a", "b"),
		Containers: []gcplan.Container{
			// Container 0: live a/b plus a dead block; sum = 100.
			container(block("a", 50), block("b", 30), block("dead0", 20)),
			// Container 1 is retained and already holds every live fingerprint
			// of container 0 (plus its own dead block).
			container(block("a", 50), block("b", 30), block("dead1", 20)),
		},
	}

	plan, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve error: %v", err)
	}
	if !reflect.DeepEqual(plan.Selected, []int{0}) {
		t.Fatalf("Selected=%v, want [0]", plan.Selected)
	}
	if plan.WriteBytes != 0 {
		t.Fatalf("WriteBytes=%d, want 0", plan.WriteBytes)
	}
	if plan.NewContainerCount != 0 || len(plan.NewContainers) != 0 {
		t.Fatalf("NewContainers=%+v, want none", plan.NewContainers)
	}
	if plan.NetReleased != 1 {
		t.Fatalf("NetReleased=%d, want 1", plan.NetReleased)
	}
	if err := gcplan.CheckPlan(input, plan); err != nil {
		t.Fatalf("CheckPlan: %v", err)
	}

	// With a generous budget the same net=1 is also reached by selecting both
	// containers and repacking a+b into one bin (80 bytes); the write-byte
	// tie-break must still prefer the zero-write [0] plan, and the lex tie
	// break prefers [0] over the symmetric [1].
	input.Budget = 1000
	generous, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve(generous) error: %v", err)
	}
	if !reflect.DeepEqual(generous.Selected, []int{0}) || generous.NetReleased != 1 {
		t.Fatalf("generous plan Selected=%v Net=%d, want [0] net 1", generous.Selected, generous.NetReleased)
	}
	if generous.WriteBytes != 0 {
		t.Fatalf("generous WriteBytes=%d, want 0 (min-write tie-break)", generous.WriteBytes)
	}
}

// Scenario 2: two selected containers share the duplicate fingerprint x.
// Dedup writes x once and merges all unique blocks into a single new
// container, releasing 2 old for 1 new (net 1). Without dedup the copied x
// would force two new containers and zero net release.
func TestScenario2_DuplicateFingerprintMergedIntoOneContainer(t *testing.T) {
	input := gcplan.Input{
		Capacity: 100,
		Budget:   200,
		Live:     gcplan.LiveSet("x", "a", "b"),
		Containers: []gcplan.Container{
			container(block("x", 40), block("a", 30)), // 70
			container(block("x", 40), block("b", 20)), // 60
		},
	}

	plan, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve error: %v", err)
	}
	if !reflect.DeepEqual(plan.Selected, []int{0, 1}) {
		t.Fatalf("Selected=%v, want [0 1]", plan.Selected)
	}
	if plan.NewContainerCount != 1 {
		t.Fatalf("NewContainerCount=%d, want 1; packing=%+v", plan.NewContainerCount, plan.NewContainers)
	}
	if plan.WriteBytes != 90 { // 40 + 30 + 20, shared x counted once
		t.Fatalf("WriteBytes=%d, want 90", plan.WriteBytes)
	}
	if plan.NetReleased != 1 {
		t.Fatalf("NetReleased=%d, want 1", plan.NetReleased)
	}
	packed := fingerprintSet(plan.NewContainers)
	want := map[string]int64{"x": 40, "a": 30, "b": 20}
	if !reflect.DeepEqual(packed, want) {
		t.Fatalf("packed fingerprints=%v, want %v", packed, want)
	}
	if plan.NewContainers[0].Used != 90 {
		t.Fatalf("container Used=%d, want 90", plan.NewContainers[0].Used)
	}
	if err := gcplan.CheckPlan(input, plan); err != nil {
		t.Fatalf("CheckPlan: %v", err)
	}

	// Dedup dividend: counting both copies of x (no elimination) yields four
	// items totaling 130 bytes and requires 2 bins, i.e. net 2-2=0 instead
	// of the dedup-aware net 1.
	naiveItems := []gcplan.Item{
		{Fingerprint: "x", Size: 40}, {Fingerprint: "a", Size: 30},
		{Fingerprint: "x-copy", Size: 40}, {Fingerprint: "b", Size: 20},
	}
	if bins := bruteMinBins(naiveItems, 100); bins != 2 {
		t.Fatalf("naive no-dedup packing bins=%d, want 2 (dedup dividend missing)", bins)
	}
}

// Scenario 3: the high-fragmentation container 0 carries three unique small
// blocks. The all-three combo packs into one new container (net 2, write 60)
// but Budget=59 blocks it by exactly one byte; the planner must fall back to
// the best feasible net-1 combo [1,2] (the two containers sharing x, merged
// into one new container with 30 written bytes).
func TestScenario3_BudgetCliffForcesSuboptimalCombo(t *testing.T) {
	makeInput := func(budget int64) gcplan.Input {
		return gcplan.Input{
			Capacity: 100,
			Budget:   budget,
			Live:     gcplan.LiveSet("h1", "h2", "h3", "h4", "h5", "h6", "x", "a", "b"),
			Containers: []gcplan.Container{
				// High-fragmentation container: six tiny unique blocks = 30 bytes.
				container(
					block("h1", 5), block("h2", 5), block("h3", 5),
					block("h4", 5), block("h5", 5), block("h6", 5),
				),
				container(block("x", 10), block("a", 10)), // 20
				container(block("x", 10), block("b", 10)), // 20, shares x with container 1
			},
		}
	}

	clamped, err := gcplan.Solve(makeInput(59))
	if err != nil {
		t.Fatalf("Solve(B=59) error: %v", err)
	}
	if !reflect.DeepEqual(clamped.Selected, []int{1, 2}) {
		t.Fatalf("B=59 Selected=%v, want [1 2]", clamped.Selected)
	}
	if clamped.NetReleased != 1 || clamped.NewContainerCount != 1 {
		t.Fatalf("B=59 net=%d bins=%d, want net 1 / 1 bin", clamped.NetReleased, clamped.NewContainerCount)
	}
	if clamped.WriteBytes != 30 { // x10 + a10 + b10, shared x once
		t.Fatalf("B=59 WriteBytes=%d, want 30", clamped.WriteBytes)
	}
	if got := fingerprintSet(clamped.NewContainers); !reflect.DeepEqual(got, map[string]int64{"x": 10, "a": 10, "b": 10}) {
		t.Fatalf("B=59 packing=%v", got)
	}
	if err := gcplan.CheckPlan(makeInput(59), clamped); err != nil {
		t.Fatalf("CheckPlan(B=59): %v", err)
	}

	// At B=60 the blocked all-three combo becomes feasible: all nine unique
	// fingerprints total exactly 60 bytes and fit in one new container,
	// giving net 3-1=2.
	unclamped, err := gcplan.Solve(makeInput(60))
	if err != nil {
		t.Fatalf("Solve(B=60) error: %v", err)
	}
	if !reflect.DeepEqual(unclamped.Selected, []int{0, 1, 2}) {
		t.Fatalf("B=60 Selected=%v, want [0 1 2]", unclamped.Selected)
	}
	if unclamped.NetReleased != 2 || unclamped.NewContainerCount != 1 {
		t.Fatalf("B=60 net=%d bins=%d, want net 2 / 1 bin", unclamped.NetReleased, unclamped.NewContainerCount)
	}
	if unclamped.WriteBytes != 60 {
		t.Fatalf("B=60 WriteBytes=%d, want 60", unclamped.WriteBytes)
	}
	if got := fingerprintSet(unclamped.NewContainers); len(got) != 9 {
		t.Fatalf("B=60 packing has %d fingerprints, want 9: %v", len(got), got)
	}
}

// Scenario 4: every feasible rewrite only swaps one full old container for
// one full new container (net 0), so no positive net release exists and the
// planner returns the empty plan.
func TestScenario4_NoPositiveNetReturnsEmptyPlan(t *testing.T) {
	input := gcplan.Input{
		Capacity: 100,
		Budget:   100, // can relocate one full container, but not both
		Live:     gcplan.LiveSet("a", "b", "c", "d"),
		Containers: []gcplan.Container{
			container(block("a", 60), block("b", 40)), // exactly C
			container(block("c", 50), block("d", 50)), // exactly C
		},
	}

	plan, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve error: %v", err)
	}
	if len(plan.Selected) != 0 || len(plan.NewContainers) != 0 {
		t.Fatalf("expected empty plan, got Selected=%v New=%+v", plan.Selected, plan.NewContainers)
	}
	if plan.NetReleased != 0 || plan.WriteBytes != 0 {
		t.Fatalf("empty plan net=%d write=%d, want 0/0", plan.NetReleased, plan.WriteBytes)
	}
	if plan.Selected == nil || plan.NewContainers == nil {
		t.Fatalf("empty slices should be non-nil for stable JSON encoding")
	}
	if err := gcplan.CheckPlan(input, plan); err != nil {
		t.Fatalf("CheckPlan: %v", err)
	}

	// Tighter budget makes even a single container infeasible; same empty answer.
	input.Budget = 40
	tight, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve(B=40) error: %v", err)
	}
	if len(tight.Selected) != 0 || tight.NetReleased != 0 {
		t.Fatalf("B=40 plan=%+v, want empty", tight)
	}
}

// Lexicographic tie-break: three identical containers holding the same live
// set. Any pair selected is fully covered by the retained third container and
// releases 2 with zero writes; among [0,1], [0,2], [1,2] the lex smallest
// vector [0,1] must win.
func TestTieBreak_LexicographicZeroWritePairs(t *testing.T) {
	input := gcplan.Input{
		Capacity: 100,
		Budget:   0,
		Live:     gcplan.LiveSet("a", "b"),
		Containers: []gcplan.Container{
			container(block("a", 40), block("b", 60)),
			container(block("a", 40), block("b", 60)),
			container(block("a", 40), block("b", 60)),
		},
	}
	plan, err := gcplan.Solve(input)
	if err != nil {
		t.Fatalf("Solve error: %v", err)
	}
	if !reflect.DeepEqual(plan.Selected, []int{0, 1}) {
		t.Fatalf("Selected=%v, want lex-smallest [0 1]", plan.Selected)
	}
	if plan.NetReleased != 2 || plan.WriteBytes != 0 || len(plan.NewContainers) != 0 {
		t.Fatalf("plan=%+v, want net 2 / zero writes / no new containers", plan)
	}
}

func TestSolve_Validation(t *testing.T) {
	valid := func() gcplan.Input {
		return gcplan.Input{
			Capacity:   100,
			Budget:     0,
			Live:       gcplan.LiveSet("a"),
			Containers: []gcplan.Container{container(block("a", 10))},
		}
	}

	t.Run("zero capacity", func(t *testing.T) {
		in := valid()
		in.Capacity = 0
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for C=0")
		}
	})
	t.Run("negative budget", func(t *testing.T) {
		in := valid()
		in.Budget = -1
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for B<0")
		}
	})
	t.Run("block larger than capacity", func(t *testing.T) {
		in := valid()
		in.Containers[0] = container(block("a", 101))
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for oversized block")
		}
	})
	t.Run("container overflow", func(t *testing.T) {
		in := valid()
		in.Containers[0] = container(block("a", 60), block("b", 50))
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for container sum > C")
		}
	})
	t.Run("too many containers", func(t *testing.T) {
		in := valid()
		in.Containers = make([]gcplan.Container, gcplan.MaxContainers+1)
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for more than MaxContainers")
		}
	})
	t.Run("conflicting fingerprint sizes", func(t *testing.T) {
		in := valid()
		in.Containers = []gcplan.Container{
			container(block("dup", 40)),
			container(block("dup", 50)),
		}
		if _, err := gcplan.Solve(in); err == nil {
			t.Fatal("expected error for same fingerprint with different sizes")
		}
	})
}

func TestSolve_NoContainers(t *testing.T) {
	plan, err := gcplan.Solve(gcplan.Input{Capacity: 100, Budget: 10, Containers: nil, Live: gcplan.LiveSet("x")})
	if err != nil {
		t.Fatalf("Solve with no containers: %v", err)
	}
	if len(plan.Selected) != 0 || len(plan.NewContainers) != 0 || plan.NetReleased != 0 {
		t.Fatalf("unexpected plan for zero containers: %+v", plan)
	}
	if plan.TotalSubsets != 1 || plan.FeasibleSubsets != 1 {
		t.Fatalf("expected one empty subset, got total=%d feasible=%d", plan.TotalSubsets, plan.FeasibleSubsets)
	}
	if err := gcplan.CheckPlan(gcplan.Input{Capacity: 100, Budget: 10}, plan); err != nil {
		t.Fatalf("CheckPlan: %v", err)
	}
}

func ExampleSolve() {
	input := gcplan.Input{
		Capacity: 100,
		Budget:   200,
		Live:     gcplan.LiveSet("x", "a", "b"),
		Containers: []gcplan.Container{
			container(block("x", 40), block("a", 30)),
			container(block("x", 40), block("b", 20)),
		},
	}
	plan, err := gcplan.Solve(input)
	if err != nil {
		panic(err)
	}
	fmt.Println(plan.Selected[0], plan.Selected[1])
	fmt.Println(plan.NewContainerCount)
	fmt.Println(plan.WriteBytes)
	fmt.Println(plan.NetReleased)
	// Output:
	// 0 1
	// 1
	// 90
	// 1
}
