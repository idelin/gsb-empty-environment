package pagedattention

import "testing"

func TestBeamGroupSwapDeduplicatesSharedBlocks(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 2, 2))
	if err != nil {
		t.Fatal(err)
	}
	a := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3, 4, 5, 6, 7, 8)
	b, err := m.ForkTable(a)
	if err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Allocated != 2 {
		t.Fatalf("setup should share two physical blocks: %+v", stats)
	}

	ops, err := m.SwapOutGroup([]*BlockTable{a, b})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 2 {
		t.Fatalf("shared blocks must be copied once, got %d ops", len(ops))
	}
	if stats := m.CPUStats(); stats.Allocated != 2 || stats.Free != 0 {
		t.Fatalf("cpu pool should hold two unique blocks: %+v", stats)
	}
	if a.SwappedNumBlocks() != 2 || b.SwappedNumBlocks() != 2 {
		t.Fatalf("both beam tables must be fully swapped")
	}

	ops, err = m.SwapInGroup([]*BlockTable{a, b})
	if err != nil {
		t.Fatal(err)
	}
	if len(ops) != 2 {
		t.Fatalf("shared blocks must be restored once, got %d ops", len(ops))
	}
	if stats := m.GPUStats(); stats.Allocated != 2 || stats.Free != 0 {
		t.Fatalf("restored beams should share two physical blocks: %+v", stats)
	}
	if stats := m.CPUStats(); stats.Allocated != 0 {
		t.Fatalf("cpu blocks leaked: %+v", stats)
	}
	if !equalTokens(a.KVTokens(), b.KVTokens()) {
		t.Fatalf("beam contents diverged after swap round trip")
	}
	if err := m.ReleaseTable(a); err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Allocated != 2 {
		t.Fatalf("second beam still references the shared blocks: %+v", stats)
	}
	if err := m.ReleaseTable(b); err != nil {
		t.Fatal(err)
	}
	if stats := m.GPUStats(); stats.Allocated != 0 || stats.Evictable != 2 {
		t.Fatalf("released shared blocks should become evictable: %+v", stats)
	}
	assertManagerInvariant(t, m)
}

func TestBeamGroupSwapOutIsAtomicOnCPUShortage(t *testing.T) {
	m, err := NewBlockManager(testConfig(4, 4, 1))
	if err != nil {
		t.Fatal(err)
	}
	a := mustTable(t, m)
	mustAppend(t, m, a, 1, 2, 3, 4, 5, 6, 7, 8)
	b, err := m.ForkTable(a)
	if err != nil {
		t.Fatal(err)
	}
	beforeGPU := m.GPUStats()
	beforeA := a.NumBlocks()
	beforeB := b.NumBlocks()
	if _, err := m.SwapOutGroup([]*BlockTable{a, b}); err == nil {
		t.Fatal("expected cpu capacity error")
	}
	if after := m.GPUStats(); after != beforeGPU {
		t.Fatalf("failed atomic swap changed gpu: before=%+v after=%+v", beforeGPU, after)
	}
	if a.NumBlocks() != beforeA || b.NumBlocks() != beforeB {
		t.Fatalf("failed atomic swap changed table shape")
	}
	if cpu := m.CPUStats(); cpu.Allocated != 0 {
		t.Fatalf("failed atomic swap leaked cpu blocks: %+v", cpu)
	}
	assertManagerInvariant(t, m)
}
