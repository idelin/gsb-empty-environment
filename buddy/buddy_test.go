package buddy

import (
	"errors"
	"math"
	"math/rand"
	"sync"
	"testing"
)

const testKB = uint64(1024)

func TestNewValidation(t *testing.T) {
	if _, err := New(0, testKB); !errors.Is(err, ErrInvalidTotal) {
		t.Fatalf("zero total: want ErrInvalidTotal, got %v", err)
	}
	if _, err := New(1024, 3); !errors.Is(err, ErrInvalidMinBlock) {
		t.Fatalf("non-power-of-two min: want ErrInvalidMinBlock, got %v", err)
	}
	if _, err := New(512, testKB); !errors.Is(err, ErrMinBlockTooBig) {
		t.Fatalf("min > total: want ErrMinBlockTooBig, got %v", err)
	}
	a, err := New(2*testKB, testKB)
	if err != nil {
		t.Fatalf("New: %v", err)
	}
	if a.MaxOrder() != 1 || a.TotalSize() != 2*testKB || a.MinBlockSize() != testKB {
		t.Fatalf("unexpected geometry: maxOrder=%d total=%d min=%d", a.MaxOrder(), a.TotalSize(), a.MinBlockSize())
	}
}

func TestOrderForSizeTable(t *testing.T) {
	cases := []struct {
		size, minBlock uint64
		want           int
	}{
		{0, testKB, 0},
		{1, testKB, 0},
		{testKB, testKB, 0},
		{testKB + 1, testKB, 1},
		{2 * testKB, testKB, 1},
		{2*testKB + 1, testKB, 2},
		{4 * testKB, testKB, 2},
		{64 * testKB, testKB, 6},
		{1 << 20, 1 << 20, 0},
		{1 << 21, 1 << 20, 1},
		{1<<20 + 1, 1 << 20, 1},
	}
	for _, tc := range cases {
		if got := OrderForSize(tc.size, tc.minBlock); got != tc.want {
			t.Errorf("OrderForSize(size=%d,min=%d)=%d want %d", tc.size, tc.minBlock, got, tc.want)
		}
	}
}

func TestAllocateErrors(t *testing.T) {
	a, err := New(4*testKB, testKB)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := a.Allocate(0); !errors.Is(err, ErrZeroSize) {
		t.Fatalf("zero alloc: %v", err)
	}
	if _, err := a.Allocate(8 * testKB); !errors.Is(err, ErrTooLarge) {
		t.Fatalf("oversize alloc: want ErrTooLarge, got %v", err)
	}
	if err := a.Free(1234); !errors.Is(err, ErrNotAllocated) {
		t.Fatalf("free unknown: want ErrNotAllocated, got %v", err)
	}
}

// TestCoalescingAddresses verifies the exact deterministic buddy layout and
// recursive merge chain for a 16KiB / 1KiB pool.
func TestCoalescingAddresses(t *testing.T) {
	a, err := New(16*testKB, testKB)
	if err != nil {
		t.Fatal(err)
	}

	addrA, err := a.Allocate(4 * testKB) // order 2 -> 0
	if err != nil {
		t.Fatal(err)
	}
	addrB, err := a.Allocate(4 * testKB) // order 2 -> 4 KiB
	if err != nil {
		t.Fatal(err)
	}
	addrC, err := a.Allocate(8 * testKB) // order 3 -> 8 KiB
	if err != nil {
		t.Fatal(err)
	}
	if addrA != 0 || addrB != 4*testKB || addrC != 8*testKB {
		t.Fatalf("addresses = %d,%d,%d want 0,%d,%d", addrA, addrB, addrC, 4*testKB, 8*testKB)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("verify after allocations: %v", err)
	}

	if err := a.Free(addrA); err != nil {
		t.Fatal(err)
	}
	if s := a.Stats(); s.CoalesceMerges != 0 {
		t.Fatalf("free A should not merge (buddy B live), merges=%d", s.CoalesceMerges)
	}

	if err := a.Free(addrB); err != nil {
		t.Fatal(err)
	}
	if s := a.Stats(); s.CoalesceMerges != 1 || s.LargestFreeBlockBytes != 8*testKB {
		t.Fatalf("free B should merge A into 8KiB block: merges=%d largest=%d", s.CoalesceMerges, s.LargestFreeBlockBytes)
	}

	if err := a.Free(addrC); err != nil {
		t.Fatal(err)
	}
	s := a.Stats()
	if s.CoalesceMerges != 2 || s.FreeBytes != 16*testKB || s.LargestFreeBlockBytes != 16*testKB {
		t.Fatalf("free C should merge whole pool: %+v", s)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("verify after full coalesce: %v", err)
	}

	addr, err := a.Allocate(16 * testKB)
	if err != nil || addr != 0 {
		t.Fatalf("realloc whole pool: addr=%d err=%v", addr, err)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("verify after realloc: %v", err)
	}
}

// TestFragmentationMetricAndBlockage fills 64 leaf blocks, frees every even
// leaf to create maximal external fragmentation, and checks the ratio and the
// inability to satisfy a 2KiB order despite 32KiB free. Then freeing the odd
// leaves must recursively coalesce the entire pool back.
func TestFragmentationMetricAndBlockage(t *testing.T) {
	const leaves = 64
	a, err := New(leaves*testKB, testKB)
	if err != nil {
		t.Fatal(err)
	}

	addrs := make([]uint64, leaves)
	for i := 0; i < leaves; i++ {
		addr, err := a.Allocate(1) // requests 1 byte -> order 0 leaf
		if err != nil {
			t.Fatalf("alloc leaf %d: %v", i, err)
		}
		addrs[i] = addr
		if addr != uint64(i)*testKB {
			t.Fatalf("leaf %d addr=%d want %d (deterministic sequential fill)", i, addr, uint64(i)*testKB)
		}
	}
	if s := a.Stats(); s.FreeBytes != 0 || s.LiveBlocks != leaves {
		t.Fatalf("pool should be full: %+v", s)
	}

	// Free alternating even leaves: every free 1KiB hole has a live buddy.
	for i := 0; i < leaves; i += 2 {
		if err := a.Free(addrs[i]); err != nil {
			t.Fatalf("free even %d: %v", i, err)
		}
	}
	s := a.Stats()
	if s.FreeBytes != 32*testKB || s.LargestFreeBlockBytes != testKB {
		t.Fatalf("fragmented state: free=%d largest=%d", s.FreeBytes, s.LargestFreeBlockBytes)
	}
	wantRatio := 1 - 1.0/32.0
	if math.Abs(s.ExternalFragmentRatio-wantRatio) > 1e-12 {
		t.Fatalf("fragment ratio=%.6f want %.6f", s.ExternalFragmentRatio, wantRatio)
	}
	if _, err := a.Allocate(2 * testKB); !errors.Is(err, ErrNoContiguous) {
		t.Fatalf("2KiB alloc under alternating fragmentation: want ErrNoContiguous, got %v", err)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("verify fragmented state: %v", err)
	}

	// Free odd leaves; recursive coalescing must restore one 64KiB block.
	for i := 1; i < leaves; i += 2 {
		if err := a.Free(addrs[i]); err != nil {
			t.Fatalf("free odd %d: %v", i, err)
		}
	}
	s = a.Stats()
	if s.CoalesceMerges != 63 {
		t.Fatalf("expected 63 coalesce merges for full binary tree, got %d", s.CoalesceMerges)
	}
	if s.FreeBytes != leaves*testKB || s.LargestFreeBlockBytes != leaves*testKB || s.ExternalFragmentRatio != 0 {
		t.Fatalf("coalesced state wrong: %+v", s)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("verify coalesced state: %v", err)
	}
}

func TestCloneIsIndependent(t *testing.T) {
	a, err := New(8*testKB, testKB)
	if err != nil {
		t.Fatal(err)
	}
	addr, err := a.Allocate(2 * testKB)
	if err != nil {
		t.Fatal(err)
	}
	clone := a.Clone()
	if err := clone.Free(addr); err != nil {
		t.Fatalf("clone free: %v", err)
	}
	if s := clone.Stats(); s.FreeBytes != 8*testKB || s.AllocatedBytes != 0 {
		t.Fatalf("clone should be fully free: %+v", s)
	}
	if s := a.Stats(); s.AllocatedBytes != 2*testKB || s.FreeBytes != 6*testKB {
		t.Fatalf("original must be unaffected by clone free: %+v", s)
	}
	if _, err := clone.Allocate(8 * testKB); err != nil {
		t.Fatalf("clone alloc whole pool after free: %v", err)
	}
	if err := a.Verify(); err != nil {
		t.Fatalf("original verify: %v", err)
	}
	if err := clone.Verify(); err != nil {
		t.Fatalf("clone verify: %v", err)
	}
}

// TestBuddyConcurrentChurn hammers the allocator from many goroutines with
// random alloc/free cycles. Verify at the end proves zero overlap and zero
// accounting drift; run under -race for lock coverage.
func TestBuddyConcurrentChurn(t *testing.T) {
	a, err := New(64<<20, testKB) // 64 MiB pool, 1 KiB leaves
	if err != nil {
		t.Fatal(err)
	}

	var wg sync.WaitGroup
	for g := 0; g < 16; g++ {
		wg.Add(1)
		go func(seed int64) {
			defer wg.Done()
			rng := rand.New(rand.NewSource(seed))
			held := make([]uint64, 0, 8)
			freeOne := func() {
				if len(held) == 0 {
					return
				}
				idx := rng.Intn(len(held))
				addr := held[idx]
				if err := a.Free(addr); err != nil {
					t.Errorf("concurrent free addr=%d: %v", addr, err)
				}
				held = append(held[:idx], held[idx+1:]...)
			}
			for i := 0; i < 300; i++ {
				switch {
				case len(held) >= 6 || rng.Intn(3) == 0:
					freeOne()
				default:
					size := uint64(1<<rng.Intn(11)) * testKB // 1 KiB .. 1 MiB
					addr, err := a.Allocate(size)
					if err == nil {
						held = append(held, addr)
					}
				}
			}
			for range held {
				freeOne()
			}
		}(int64(g + 1))
	}
	wg.Wait()

	if err := a.Verify(); err != nil {
		t.Fatalf("post-churn verify: %v", err)
	}
	s := a.Stats()
	if s.LiveBlocks != 0 || s.AllocatedBytes != 0 || s.FreeBytes != 64<<20 {
		t.Fatalf("all blocks should be returned: live=%d alloc=%d free=%d", s.LiveBlocks, s.AllocatedBytes, s.FreeBytes)
	}
}

func TestAllocationSnapshotSorted(t *testing.T) {
	a, err := New(16*testKB, testKB)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := a.Allocate(4 * testKB); err != nil {
		t.Fatal(err)
	}
	if _, err := a.Allocate(4 * testKB); err != nil {
		t.Fatal(err)
	}
	allocs := a.Allocations()
	if len(allocs) != 2 || allocs[0].Addr >= allocs[1].Addr {
		t.Fatalf("allocations not sorted: %+v", allocs)
	}
	if got, ok := a.Lookup(allocs[0].Addr); !ok || got.Order != 2 || got.Size != 4*testKB {
		t.Fatalf("lookup mismatch: %+v ok=%v", got, ok)
	}
}
