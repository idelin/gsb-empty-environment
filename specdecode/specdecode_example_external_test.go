package specdecode_test

import (
	"fmt"
	"math/rand"

	"prescreen.local/ps-16fdef20f0/specdecode"
)

// Example verifies the public, importable API end to end: build a draft tree,
// derive masks and positions, run stochastic verification, and compact KV.
func Example() {
	// Two-root-sibling draft tree plus one grandchild.
	tree, err := specdecode.NewDraftTree(
		[]int{0, 1, 2, 3},
		[]int{-1, 0, 0, 1},
	)
	if err != nil {
		panic(err)
	}

	mask := tree.CausalMask()
	fmt.Println("mask root self-visible:", mask[0][0])
	fmt.Println("position ids:", tree.PositionIDs(8))

	const V = 4
	rootTarget := []float64{0.5, 0.2, 0.2, 0.1}
	rootDraft := []float64{0.4, 0.3, 0.2, 0.1}
	next := []float64{0.5, 0.3, 0.15, 0.05}
	draft := []float64{0.2, 0.5, 0.2, 0.1}

	result, err := specdecode.Verify(&specdecode.VerifyInput{
		Tree:        tree,
		PrefixLen:   8,
		RootTarget:  rootTarget,
		RootDraft:   rootDraft,
		Targets:     [][]float64{next, next, next, next},
		Drafts:      [][]float64{draft, draft, nil, nil},
		Temperature: 1,
		Rand:        rand.New(rand.NewSource(1)),
	})
	if err != nil {
		panic(err)
	}
	fmt.Printf("accepted %d token(s), bonus token %d, new prefix %d\n",
		result.AcceptedLen, result.BonusToken, result.NewPrefixLen)

	pool, err := specdecode.NewBlockPool(16, 1)
	if err != nil {
		panic(err)
	}
	cache, err := specdecode.NewKVCache(pool, tree.Len()+8, 2)
	if err != nil {
		panic(err)
	}
	treeSlots := []int{0, 1, 2, 3}
	keys := [][]float64{{1, 1}, {2, 2}, {3, 3}, {4, 4}}
	vals := [][]float64{{5, 5}, {6, 6}, {7, 7}, {8, 8}}
	if err := cache.WriteTree(treeSlots, keys, vals); err != nil {
		panic(err)
	}
	dests := make([]int, result.AcceptedLen)
	for i := range dests {
		dests[i] = 8 + i
	}
	plan, err := cache.BuildTreeCompactionPlan(result.AcceptedFlat, dests, treeSlots)
	if err != nil {
		panic(err)
	}
	if err := cache.ApplyPlan(plan); err != nil {
		panic(err)
	}
	fmt.Println("compaction applied, free slots:", cache.FreeSlots())

	// Output:
	// mask root self-visible: true
	// position ids: [8 9 10 9]
	// accepted 2 token(s), bonus token 0, new prefix 11
	// compaction applied, free slots: 10
}
