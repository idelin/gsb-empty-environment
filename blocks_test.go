package pagedattention

import (
	"errors"
	"testing"
)

func testConfig(blockSize, gpu, cpu int) Config {
	return Config{
		BlockSize:           blockSize,
		NumGPUBlocks:        gpu,
		NumCPUBlocks:        cpu,
		MaxNumBatchedTokens: 64,
		PreemptionMode:      PreemptSwap,
	}
}

func assertManagerInvariant(t *testing.T, m *BlockManager) {
	t.Helper()
	if err := m.CheckInvariant(); err != nil {
		t.Fatalf("manager invariant: %v", err)
	}
	gpu := m.GPUStats()
	if err := gpu.Check(); err != nil {
		t.Fatalf("gpu conservation: %v", err)
	}
	cpu := m.CPUStats()
	if cpu.Allocated+cpu.Free != cpu.Total {
		t.Fatalf("cpu conservation: allocated=%d free=%d total=%d",
			cpu.Allocated, cpu.Free, cpu.Total)
	}
}

func mustTable(t *testing.T, m *BlockManager) *BlockTable {
	t.Helper()
	return m.NewBlockTable()
}

func mustAppend(t *testing.T, m *BlockManager, table *BlockTable, tokens ...int) []CopyOp {
	t.Helper()
	ids := make([]TokenID, len(tokens))
	for i, tok := range tokens {
		ids[i] = TokenID(tok)
	}
	ops, err := m.AppendTokens(table, ids)
	if err != nil {
		t.Fatalf("append: %v", err)
	}
	assertManagerInvariant(t, m)
	return ops
}

func tokensOf(values ...int) []TokenID {
	out := make([]TokenID, len(values))
	for i, value := range values {
		out[i] = TokenID(value)
	}
	return out
}

func TestPrefixCacheHashChainAndLifecycle(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 8, 8))
	if err != nil {
		t.Fatal(err)
	}
	prefix := tokensOf(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12)

	t1 := mustTable(t, m)
	mustAppend(t, m, t1, 1, 2, 3)
	if keys := m.GPUStats().PrefixKeys; keys != 0 {
		t.Fatalf("partial block must not enter prefix cache, keys=%d", keys)
	}
	mustAppend(t, m, t1, 4, 5, 6, 7, 8, 9, 10, 11, 12)
	if keys := m.GPUStats().PrefixKeys; keys != 3 {
		t.Fatalf("expected 3 full prefix blocks, got %d", keys)
	}
	if hit := m.PrefixHit(prefix); hit.NumTokens != 12 || len(hit.Blocks) != 3 {
		t.Fatalf("unexpected prefix hit: %+v", hit)
	}

	t2 := mustTable(t, m)
	matched, err := m.AttachPrefix(t2, prefix[:8])
	if err != nil {
		t.Fatal(err)
	}
	if matched != 8 || t2.NumBlocks() != 2 {
		t.Fatalf("matched=%d blocks=%d", matched, t2.NumBlocks())
	}
	if stats := m.GPUStats(); stats.Allocated != 3 || stats.Evictable != 0 {
		t.Fatalf("shared active blocks: %+v", stats)
	}

	if err := m.ReleaseTable(t1); err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Allocated != 2 || stats.Evictable != 1 {
		t.Fatalf("zero-ref full block should become evictable: %+v", stats)
	}

	t3 := mustTable(t, m)
	matched, err = m.AttachPrefix(t3, prefix)
	if err != nil {
		t.Fatal(err)
	}
	if matched != 12 {
		t.Fatalf("evictable prefix should be reusable, matched=%d", matched)
	}
	if stats := m.GPUStats(); stats.Allocated != 3 || stats.Evictable != 0 {
		t.Fatalf("prefix hit should reacquire evictable blocks: %+v", stats)
	}

	if err := m.ReleaseTable(t2); err != nil {
		t.Fatal(err)
	}
	if err := m.ReleaseTable(t3); err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Allocated != 0 || stats.Evictable != 3 {
		t.Fatalf("all full blocks should remain in evictor: %+v", stats)
	}
	assertManagerInvariant(t, m)
}

func TestLRUEvictionOnlyWhenFreeIsNeeded(t *testing.T) {
	m, err := NewBlockManager(testConfig(2, 4, 0))
	if err != nil {
		t.Fatal(err)
	}
	a := mustTable(t, m)
	b := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3, 4)
	mustAppend(t, m, b, 5, 6, 7, 8)
	if stats := m.GPUStats(); stats.Free != 0 || stats.Evictable != 0 {
		t.Fatalf("expected fully allocated gpu: %+v", stats)
	}
	aBlocks := a.BlockIDs()
	bBlocks := b.BlockIDs()
	if err := m.ReleaseTable(a); err != nil {
		t.Fatal(err)
	}
	order := m.EvictableIDs()
	if len(order) != 2 {
		t.Fatalf("expected 2 evictable blocks, got %v", order)
	}
	for _, id := range aBlocks {
		if !containsBlock(order, id) {
			t.Fatalf("released a block %d missing from lru: %v", id, order)
		}
	}
	if err := m.EnsureFree(0); err != nil {
		t.Fatal(err)
	}
	if got := m.EvictableIDs(); len(got) != 2 {
		t.Fatalf("EnsureFree(0) must not evict, lru=%v", got)
	}
	if err := m.EnsureFree(1); err != nil {
		t.Fatal(err)
	}
	if got := m.EvictableIDs(); len(got) != 1 || got[0] == order[0] {
		t.Fatalf("expected oldest evictable block %d to be evicted, lru=%v", order[0], got)
	}
	if stats := m.GPUStats(); stats.Free != 1 || stats.Evictable != 1 || stats.Allocated != 2 {
		t.Fatalf("unexpected stats after lru eviction: %+v", stats)
	}
	for _, id := range bBlocks {
		if containsBlock(m.EvictableIDs(), id) {
			t.Fatalf("active block %d must not be evictable", id)
		}
	}
	assertManagerInvariant(t, m)
}

func TestUnreferencedPartialBlockIsFreedNotCached(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 1, 0))
	if err != nil {
		t.Fatal(err)
	}
	table := mustTable(t, m)
	mustAppend(t, m, table, 1, 2, 3)
	if stats := m.GPUStats(); stats.Allocated != 1 || stats.Evictable != 0 {
		t.Fatalf("partial block should be allocated: %+v", stats)
	}
	if err := m.EnsureFree(1); err == nil {
		t.Fatal("active partial block must not satisfy eviction request")
	} else {
		var oom *OutOfMemoryError
		if !errors.As(err, &oom) || oom.Device != DeviceGPU {
			t.Fatalf("expected gpu oom, got %v", err)
		}
	}
	if err := m.ReleaseTable(table); err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Free != 1 || stats.Evictable != 0 || stats.PrefixKeys != 0 {
		t.Fatalf("partial block should be freed directly: %+v", stats)
	}
	assertManagerInvariant(t, m)
}

func TestCopyOnWriteIsolation(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 8, 8))
	if err != nil {
		t.Fatal(err)
	}
	a := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3)
	b, err := m.ForkTable(a)
	if err != nil {
		t.Fatal(err)
	}
	sharedID := a.BlockIDs()[0]
	if got := m.gpu[sharedID].refs; got != 2 {
		t.Fatalf("expected shared block refs=2, got %d", got)
	}

	ops := mustAppend(t, m, a, 4)
	if len(ops) != 1 || ops[0].Kind != CopyGPUToGPU || ops[0].Tokens != 3 {
		t.Fatalf("expected a 3-token GPU copy, got %+v", ops)
	}
	if len(a.BlockIDs()) != 1 || a.BlockIDs()[0] == sharedID {
		t.Fatal("copy-on-write must allocate a different physical block")
	}
	if got := m.gpu[sharedID].refs; got != 1 {
		t.Fatalf("source refs should decrement to 1, got %d", got)
	}
	if got := a.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3, 4)) {
		t.Fatalf("a contents=%v", got)
	}
	if got := b.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3)) {
		t.Fatalf("b was polluted: %v", got)
	}

	mustAppend(t, m, b, 9)
	if got := b.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3, 9)) {
		t.Fatalf("b contents=%v", got)
	}
	if got := a.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3, 4)) {
		t.Fatalf("a was polluted after b append: %v", got)
	}
	assertManagerInvariant(t, m)
}

func TestCopyOnWriteThenFillAcrossBlockBoundary(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 8, 8))
	if err != nil {
		t.Fatal(err)
	}
	a := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3)
	b, err := m.ForkTable(a)
	if err != nil {
		t.Fatal(err)
	}
	ops := mustAppend(t, m, a, 4, 5, 6, 7, 8)
	if len(ops) != 1 || ops[0].Tokens != 3 {
		t.Fatalf("expected one copy for the shared partial tail, got %+v", ops)
	}
	if got := a.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3, 4, 5, 6, 7, 8)) {
		t.Fatalf("a contents=%v", got)
	}
	if got := b.KVTokens(); !equalTokens(got, tokensOf(1, 2, 3)) {
		t.Fatalf("b was polluted=%v", got)
	}
	if a.NumBlocks() != 2 || len(a.Hashes()) != 2 {
		t.Fatalf("a should own two full blocks: blocks=%d hashes=%d",
			a.NumBlocks(), len(a.Hashes()))
	}
	if hit := m.PrefixHit(tokensOf(1, 2, 3, 4, 5, 6, 7, 8)); hit.NumTokens != 8 {
		t.Fatalf("filled CoW chain should be cached: %+v", hit)
	}
	assertManagerInvariant(t, m)
}

func TestSwapOutAndSwapInPreserveKV(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 4, 4))
	if err != nil {
		t.Fatal(err)
	}
	table := mustTable(t, m)
	mustAppend(t, m, table, 1, 2, 3, 4, 5, 6)
	want := table.KVTokens()
	ops, err := m.SwapOut(table)
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 2 || table.GPUNumBlocks() != 0 || table.SwappedNumBlocks() != 2 {
		t.Fatalf("unexpected swap-out state: ops=%+v table=%d/%d",
			ops, table.GPUNumBlocks(), table.SwappedNumBlocks())
	}
	if stats := m.CPUStats(); stats.Allocated != 2 || stats.Free != 2 {
		t.Fatalf("cpu pool after swap-out: %+v", stats)
	}
	ops, err = m.SwapIn(table)
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 2 || table.GPUNumBlocks() != 2 || table.SwappedNumBlocks() != 0 {
		t.Fatalf("unexpected swap-in state: ops=%+v", ops)
	}
	if got := table.KVTokens(); !equalTokens(got, want) {
		t.Fatalf("swap round trip mismatch: got %v want %v", got, want)
	}
	if stats := m.CPUStats(); stats.Allocated != 0 {
		t.Fatalf("cpu blocks leaked: %+v", stats)
	}
	assertManagerInvariant(t, m)
}

func TestSwapOutIsAtomicWhenCPUPoolIsTooSmall(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 4, 1))
	if err != nil {
		t.Fatal(err)
	}
	table := mustTable(t, m)
	mustAppend(t, m, table, 1, 2, 3, 4, 5, 6)
	before := m.GPUStats()
	_, err = m.SwapOut(table)
	if err == nil {
		t.Fatal("expected cpu swap capacity error")
	}
	if table.GPUNumBlocks() != 2 || table.SwappedNumBlocks() != 0 {
		t.Fatalf("failed swap must not mutate table: %+v", table)
	}
	if after := m.GPUStats(); after != before {
		t.Fatalf("failed swap changed gpu stats: before=%+v after=%+v", before, after)
	}
	if cpu := m.CPUStats(); cpu.Allocated != 0 {
		t.Fatalf("failed swap leaked cpu blocks: %+v", cpu)
	}
	assertManagerInvariant(t, m)
}

func TestHashChainSeparatesDifferentParents(t *testing.T) {
	parentA := HashBlock(BlockHash{}, tokensOf(1, 2, 3, 4))
	parentB := HashBlock(BlockHash{}, tokensOf(1, 2, 3, 5))
	childA := HashBlock(parentA, tokensOf(6, 7, 8, 9))
	childB := HashBlock(parentB, tokensOf(6, 7, 8, 9))
	if childA == childB {
		t.Fatal("child hashes must include parent hash")
	}
	hashes := PrefixHashes(tokensOf(1, 2, 3, 4, 6, 7, 8, 9), 4)
	if len(hashes) != 2 || hashes[0] != parentA || hashes[1] != childA {
		t.Fatalf("unexpected prefix chain: %v", hashes)
	}
}

func TestEvictionPromotesActiveDuplicatePrefixBlock(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 2, 0))
	if err != nil {
		t.Fatal(err)
	}
	tokens := tokensOf(1, 2, 3, 4)
	a := mustTable(t, m)
	b := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3, 4)
	mustAppend(t, m, b, 1, 2, 3, 4)
	hash := HashBlock(BlockHash{}, tokens)
	if got := m.prefix[hash]; got != a.BlockIDs()[0] {
		t.Fatalf("first block should be canonical, got %d", got)
	}
	if err := m.ReleaseTable(a); err != nil {
		t.Fatal(err)
	}
	c := mustTable(t, m)
	mustAppend(t, m, c, 5, 6, 7, 8)
	if got := m.prefix[hash]; got != b.BlockIDs()[0] {
		t.Fatalf("active duplicate should be promoted, canonical=%d want=%d",
			got, b.BlockIDs()[0])
	}
	if hit := m.PrefixHit(tokens); hit.NumTokens != 4 || hit.Blocks[0] != b.BlockIDs()[0] {
		t.Fatalf("prefix hit lost active duplicate: %+v", hit)
	}
	assertManagerInvariant(t, m)
}

func containsBlock(ids []BlockID, target BlockID) bool {
	for _, id := range ids {
		if id == target {
			return true
		}
	}
	return false
}

func equalTokens(a, b []TokenID) bool {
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
