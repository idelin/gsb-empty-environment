package specdecode

import (
	"math/rand"
	"reflect"
	"testing"
)

func vec(id, dim int) []float64 {
	v := make([]float64, dim)
	for i := range v {
		v[i] = float64(id) + float64(i)/100
	}
	return v
}

func assertVec(t *testing.T, got []float64, wantID, dim int) {
	t.Helper()
	want := vec(wantID, dim)
	if !reflect.DeepEqual(got, want) {
		t.Fatalf("vector = %v, want node %d vector %v", got, wantID, want)
	}
}

func TestTreeCompactionAndRejectedBranchReclaim(t *testing.T) {
	const (
		numSlots  = 16
		blockSize = 4
		numBlocks = 4
		dim       = 2
		prefixLen = 4
		treeNodes = 6
	)
	pool, err := NewBlockPool(numBlocks, blockSize)
	if err != nil {
		t.Fatal(err)
	}
	cache, err := NewKVCache(pool, numSlots, dim)
	if err != nil {
		t.Fatal(err)
	}

	// Stable prefix occupies slots 0..3.
	prefixSlots := []int{0, 1, 2, 3}
	prefixKeys := make([][]float64, len(prefixSlots))
	prefixVals := make([][]float64, len(prefixSlots))
	for i := range prefixSlots {
		prefixKeys[i] = vec(100+i, dim)
		prefixVals[i] = vec(200+i, dim)
	}
	if err := cache.WriteTree(prefixSlots, prefixKeys, prefixVals); err != nil {
		t.Fatalf("prefix WriteTree: %v", err)
	}

	// Tree nodes 0..5 land in scattered temporary slots 4..9.
	treeSlots := []int{4, 5, 6, 7, 8, 9}
	keys := make([][]float64, treeNodes)
	values := make([][]float64, treeNodes)
	for j := 0; j < treeNodes; j++ {
		keys[j] = vec(j, dim)
		values[j] = vec(50+j, dim)
	}
	if err := cache.WriteTree(treeSlots, keys, values); err != nil {
		t.Fatalf("tree WriteTree: %v", err)
	}
	if cache.FreeSlots() != numSlots-prefixLen-treeNodes {
		t.Fatalf("FreeSlots after writes = %d", cache.FreeSlots())
	}
	if pool.FreeBlocks() != 1 { // blocks 0 and 1 retained
		t.Fatalf("FreeBlocks after writes = %d, want 1", pool.FreeBlocks())
	}

	// Accepted path nodes 0 and 2 compact to prefixLen and prefixLen+1.
	accepted := []int{0, 2}
	destinations := []int{prefixLen, prefixLen + 1}
	plan, err := cache.BuildTreeCompactionPlan(accepted, destinations, treeSlots)
	if err != nil {
		t.Fatalf("BuildTreeCompactionPlan: %v", err)
	}
	if err := cache.ApplyPlan(plan); err != nil {
		t.Fatalf("ApplyPlan: %v", err)
	}

	// Accepted K/V states land in the compacted prefix, in path order.
	assertVec(t, cache.SlotKey(prefixLen), 0, dim)
	assertVec(t, cache.SlotValue(prefixLen), 50, dim)
	assertVec(t, cache.SlotKey(prefixLen+1), 2, dim)
	assertVec(t, cache.SlotValue(prefixLen+1), 52, dim)
	if cache.SlotNode(prefixLen) != 0 || cache.SlotNode(prefixLen+1) != 2 {
		t.Fatalf("accepted node tags = %d,%d, want 0,2",
			cache.SlotNode(prefixLen), cache.SlotNode(prefixLen+1))
	}

	// Every rejected branch slot must be empty with no vector leakage.
	for _, s := range []int{6, 7, 8, 9} {
		if cache.SlotNode(s) != -1 {
			t.Fatalf("rejected slot %d still occupied by node %d", s, cache.SlotNode(s))
		}
		if cache.SlotKey(s) != nil || cache.SlotValue(s) != nil {
			t.Fatalf("rejected slot %d retains K/V data", s)
		}
	}

	// Stable prefix untouched.
	for i, s := range prefixSlots {
		assertVec(t, cache.SlotKey(s), 100+i, dim)
		assertVec(t, cache.SlotValue(s), 200+i, dim)
	}

	// Dynamic paged blocks: all ten occupied slots initially grabbed blocks,
	// and compaction releases every block except the two backing the compacted
	// accepted prefix (which merge onto the first retained blocks).
	if pool.FreeBlocks() != numBlocks-2 {
		t.Fatalf("FreeBlocks after compaction = %d, want %d", pool.FreeBlocks(), numBlocks-2)
	}
	// Every remaining occupied slot must reference a block with positive refs
	// and rejected slots must have no backing block.
	occupied := append([]int{}, prefixSlots...)
	occupied = append(occupied, prefixLen, prefixLen+1)
	for _, s := range occupied {
		if cache.BlockRefs(s) <= 0 {
			t.Fatalf("occupied slot %d has block refs %d", s, cache.BlockRefs(s))
		}
	}
	for _, s := range []int{6, 7, 8, 9} {
		if cache.SlotNode(s) != -1 {
			t.Fatalf("rejected slot %d still tagged with node %d", s, cache.SlotNode(s))
		}
	}
	// Rejected slots may share a physical block group with surviving slots;
	// what must hold exactly is that total block refs equal occupied slots.
	totalRefs := 0
	for _, b := range pool.blocks {
		totalRefs += b.refs
	}
	if totalRefs != prefixLen+len(accepted) {
		t.Fatalf("total block refs = %d, want %d occupied slots", totalRefs, prefixLen+len(accepted))
	}
	if cache.FreeSlots() != numSlots-(prefixLen+len(accepted)) {
		t.Fatalf("FreeSlots after compaction = %d", cache.FreeSlots())
	}
}

func TestCompactionOverlappingMovesAndCycles(t *testing.T) {
	t.Run("backward chain", func(t *testing.T) {
		// Slots 1,2,3 collapse into 0,1,2 with full overlap.
		plan, err := BuildCompactionPlan(
			[]Move{{Src: 3, Dst: 2}, {Src: 2, Dst: 1}, {Src: 1, Dst: 0}},
			[]int{3}, 8)
		if err != nil {
			t.Fatal(err)
		}
		// Safe order must read every source before it gets overwritten:
		// 1->0, then 2->1, then 3->2.
		wantOps := []Op{
			{Kind: OpMove, Src: 1, Dst: 0},
			{Kind: OpMove, Src: 2, Dst: 1},
			{Kind: OpMove, Src: 3, Dst: 2},
			{Kind: OpClear, Src: 3, Dst: -1},
		}
		if !reflect.DeepEqual(plan.Ops, wantOps) {
			t.Fatalf("backward chain ops = %+v, want %+v", plan.Ops, wantOps)
		}
	})

	t.Run("three slot cycle", func(t *testing.T) {
		pool, err := NewBlockPool(2, 4)
		if err != nil {
			t.Fatal(err)
		}
		cache, err := NewKVCache(pool, 8, 1)
		if err != nil {
			t.Fatal(err)
		}
		slots := []int{2, 3, 4}
		keys := [][]float64{{20}, {30}, {40}}
		vals := [][]float64{{21}, {31}, {41}}
		if err := cache.WriteTree(slots, keys, vals); err != nil {
			t.Fatal(err)
		}

		// Cycle: 2->3, 3->4, 4->2. No topological ordering exists without
		// scratch storage.
		plan, err := BuildCompactionPlan(
			[]Move{{Src: 2, Dst: 3}, {Src: 3, Dst: 4}, {Src: 4, Dst: 2}},
			nil, 8)
		if err != nil {
			t.Fatal(err)
		}
		hasScratch := false
		for _, op := range plan.Ops {
			if op.Kind == OpScratchLoad || op.Kind == OpScratchStore {
				hasScratch = true
			}
		}
		if !hasScratch {
			t.Fatalf("cyclic plan must use scratch: %+v", plan.Ops)
		}
		if err := cache.ApplyPlan(plan); err != nil {
			t.Fatalf("ApplyPlan cycle: %v", err)
		}

		// Every original vector reaches exactly the right destination.
		assertVec(t, cache.SlotKey(3), 20, 1)
		assertVec(t, cache.SlotKey(4), 30, 1)
		assertVec(t, cache.SlotKey(2), 40, 1)
		assertVec(t, cache.SlotValue(3), 21, 1)
		assertVec(t, cache.SlotValue(4), 31, 1)
		assertVec(t, cache.SlotValue(2), 41, 1)
		// After 2->3, 3->4, 4->2: slot2 holds original node 2, slot3 node 0,
		// slot4 node 1.
		if cache.SlotNode(2) != 2 || cache.SlotNode(3) != 0 || cache.SlotNode(4) != 1 {
			t.Fatalf("cycle node tags = (%d,%d,%d), want (2,0,1)",
				cache.SlotNode(2), cache.SlotNode(3), cache.SlotNode(4))
		}
		if cache.FreeSlots() != 5 {
			t.Fatalf("FreeSlots after cycle = %d, want 5", cache.FreeSlots())
		}
	})
}

func TestCompactionFuzzNoPollution(t *testing.T) {
	const (
		trials   = 300
		numSlots = 12
		blockSz  = 3
		dim      = 3
	)
	rng := rand.New(rand.NewSource(99))

	for trial := 0; trial < trials; trial++ {
		pool, err := NewBlockPool(4, blockSz)
		if err != nil {
			t.Fatal(err)
		}
		cache, err := NewKVCache(pool, numSlots, dim)
		if err != nil {
			t.Fatal(err)
		}

		n := 4 + rng.Intn(5) // 4..8 occupied slots
		perm := rng.Perm(numSlots)
		srcSlots := perm[:n]
		keys := make([][]float64, n)
		vals := make([][]float64, n)
		nodeOf := make(map[int]int, n)
		for j, s := range srcSlots {
			keys[j] = vec(trial*100+j, dim)
			vals[j] = vec(trial*100+j+7, dim)
			nodeOf[s] = j
		}
		if err := cache.WriteTree(srcSlots, keys, vals); err != nil {
			t.Fatalf("trial %d WriteTree: %v", trial, err)
		}

		// Permute occupied slots; destinations may overlap sources arbitrarily,
		// producing chains, cycles and disjoint moves.
		dstSlots := append([]int(nil), srcSlots...)
		rng.Shuffle(len(dstSlots), func(i, j int) { dstSlots[i], dstSlots[j] = dstSlots[j], dstSlots[i] })
		moves := make([]Move, 0, n)
		expected := make(map[int]int) // destination slot -> source node
		for j, src := range srcSlots {
			dst := dstSlots[j]
			expected[dst] = nodeOf[src]
			if src != dst {
				moves = append(moves, Move{Src: src, Dst: dst})
			}
		}

		plan, err := BuildCompactionPlan(moves, nil, numSlots)
		if err != nil {
			t.Fatalf("trial %d plan: %v", trial, err)
		}
		if err := cache.ApplyPlan(plan); err != nil {
			t.Fatalf("trial %d apply: %v", trial, err)
		}

		for dst, wantNode := range expected {
			if cache.SlotNode(dst) != wantNode {
				t.Fatalf("trial %d slot %d node = %d, want %d", trial, dst, cache.SlotNode(dst), wantNode)
			}
			assertVec(t, cache.SlotKey(dst), trial*100+wantNode, dim)
			assertVec(t, cache.SlotValue(dst), trial*100+wantNode+7, dim)
		}
		if cache.FreeSlots() != numSlots-n {
			t.Fatalf("trial %d FreeSlots = %d, want %d", trial, cache.FreeSlots(), numSlots-n)
		}
		totalRefs := 0
		for _, b := range pool.blocks {
			totalRefs += b.refs
		}
		if totalRefs != n {
			t.Fatalf("trial %d total block refs = %d, want %d", trial, totalRefs, n)
		}
	}
}

func TestCompactionPlanValidation(t *testing.T) {
	if _, err := BuildCompactionPlan(nil, nil, 0); err == nil {
		t.Fatal("zero-slot cache must error")
	}
	if _, err := BuildCompactionPlan([]Move{{Src: 0, Dst: 9}}, nil, 4); err == nil {
		t.Fatal("out-of-range destination must error")
	}
	if _, err := BuildCompactionPlan(
		[]Move{{Src: 0, Dst: 1}, {Src: 2, Dst: 1}}, nil, 4); err == nil {
		t.Fatal("duplicate destination must error")
	}
	if _, err := BuildCompactionPlan(
		[]Move{{Src: 0, Dst: 1}}, []int{1}, 4); err == nil {
		t.Fatal("clear slot overlapping a destination must error")
	}

	pool, err := NewBlockPool(2, 4)
	if err != nil {
		t.Fatal(err)
	}
	cache, err := NewKVCache(pool, 8, 2)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := cache.BuildTreeCompactionPlan([]int{7}, []int{1}, []int{2, 3}); err == nil {
		t.Fatal("accepted node missing from treeSlots must error")
	}

	// Writing into an occupied slot must be rejected.
	if err := cache.WriteTree([]int{0}, [][]float64{{1, 1}}, [][]float64{{2, 2}}); err != nil {
		t.Fatal(err)
	}
	if err := cache.WriteTree([]int{0}, [][]float64{{1, 1}}, [][]float64{{2, 2}}); err == nil {
		t.Fatal("duplicate WriteTree slot must error")
	}
}

// TestEndToEndVerifyThenCompaction runs one full speculative round: tree
// forward writes K/V into scattered slots, verification selects an accepted
// path, and the cache compacts exactly that path while reclaiming all rejected
// branches and their physical blocks.
func TestEndToEndVerifyThenCompaction(t *testing.T) {
	const (
		V        = 4
		numSlots = 12
		dim      = 2
		prefix   = 2
	)
	// One-slot blocks make physical reclamation observable per rejected slot.
	pool, err := NewBlockPool(numSlots, 1)
	if err != nil {
		t.Fatal(err)
	}
	cache, err := NewKVCache(pool, numSlots, dim)
	if err != nil {
		t.Fatal(err)
	}

	tree, err := NewDraftTree(
		// Three-node tree: root 0 with two leaf level-1 siblings 1 (token 1)
		// and 2 (token 2). Accepting node 2 ends at a leaf.
		[]int{0, 1, 2},
		[]int{-1, 0, 0},
	)
	if err != nil {
		t.Fatal(err)
	}
	// Flattened tree is already in canonical order; remap expectations.
	treeSlots := []int{2, 3, 4}
	keys := make([][]float64, tree.Len())
	vals := make([][]float64, tree.Len())
	for j := 0; j < tree.Len(); j++ {
		keys[j] = vec(10+j, dim)
		vals[j] = vec(30+j, dim)
	}
	if err := cache.WriteTree(treeSlots, keys, vals); err != nil {
		t.Fatal(err)
	}

	rootP := []float64{0.5, 0.2, 0.2, 0.1}
	rootQ := []float64{0.4, 0.3, 0.2, 0.1}
	p1 := []float64{0.50, 0.30, 0.15, 0.05}
	q1 := []float64{0.20, 0.50, 0.20, 0.10}

	// Accept node0; at level 1 reject flat node1 (token 1, accept prob 0.6),
	// accept flat node2 (token 2, accept prob 0.75). Node 2 is a leaf, so the
	// leaf bonus follows Targets[2].
	rng := &scriptedRNG{t: t, draws: []float64{0.1, 0.7, 0.5, 0.0}}
	res, err := Verify(&VerifyInput{
		Tree:        tree,
		PrefixLen:   prefix,
		RootTarget:  rootP,
		RootDraft:   rootQ,
		Targets:     [][]float64{p1, p1, p1},
		Drafts:      [][]float64{q1, nil, nil},
		Temperature: 1,
		Rand:        rng,
	})
	if err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(res.AcceptedFlat, []int{0, 2}) {
		t.Fatalf("accepted path = %v, want [0 2]", res.AcceptedFlat)
	}

	destinations := make([]int, res.AcceptedLen)
	for i := range destinations {
		destinations[i] = prefix + i
	}
	plan, err := cache.BuildTreeCompactionPlan(res.AcceptedFlat, destinations, treeSlots)
	if err != nil {
		t.Fatal(err)
	}
	if err := cache.ApplyPlan(plan); err != nil {
		t.Fatal(err)
	}

	assertVec(t, cache.SlotKey(prefix), 10, dim)
	assertVec(t, cache.SlotKey(prefix+1), 12, dim)
	assertVec(t, cache.SlotValue(prefix), 30, dim)
	assertVec(t, cache.SlotValue(prefix+1), 32, dim)
	// Slot 3 is a compaction destination (node 2 moves into it); only slot 4,
	// which backs no accepted node, must be fully reclaimed.
	for _, s := range []int{4} {
		if cache.SlotNode(s) != -1 || cache.SlotKey(s) != nil {
			t.Fatalf("rejected slot %d not reclaimed: node=%d", s, cache.SlotNode(s))
		}
	}
	if cache.SlotNode(prefix+1) != 2 {
		t.Fatalf("destination slot %d holds node %d, want 2", prefix+1, cache.SlotNode(prefix+1))
	}
	if res.NewPrefixLen != prefix+res.AcceptedLen+1 {
		t.Fatalf("NewPrefixLen = %d, want %d", res.NewPrefixLen, prefix+res.AcceptedLen+1)
	}
}
