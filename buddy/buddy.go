// Package buddy implements a power-of-two buddy memory pool used to model
// contiguous GPU memory regions for an inference resource manager.
//
// The pool is one contiguous address range of TotalSize bytes split into
// MinBlockSize-sized leaves. A live block of order o occupies
// MinBlockSize*2^o bytes and is aligned to that size. Allocation rounds a
// request up to the smallest fitting order and splits larger free blocks
// down the buddy tree in O(log N) steps, where N = TotalSize/MinBlockSize is
// the number of leaf blocks. Freeing a block returns it to its order list
// and recursively merges it with a free buddy of the same order.
//
// All methods are safe for concurrent use. Addresses are offsets in
// [0, TotalSize); the caller may treat offset 0 as the device base address.
package buddy

import (
	"errors"
	"fmt"
	"math/bits"
	"sort"
	"sync"
)

// Sentinel errors returned by the allocator. Callers can use errors.Is.
var (
	ErrInvalidTotal    = errors.New("buddy: total size must be a positive power of two")
	ErrInvalidMinBlock = errors.New("buddy: min block size must be a positive power of two")
	ErrMinBlockTooBig  = errors.New("buddy: min block size exceeds total size")
	ErrZeroSize        = errors.New("buddy: requested size must be positive")
	ErrTooLarge        = errors.New("buddy: request exceeds the largest pool block")
	ErrNoContiguous    = errors.New("buddy: no free block of the required contiguous order")
	ErrNotAllocated    = errors.New("buddy: address is not the start of a live allocation")
)

// Allocation describes one live buddy block.
type Allocation struct {
	// Addr is the block start offset.
	Addr uint64
	// Order is the buddy order; block size is MinBlockBytes << Order.
	Order int
	// Size is the rounded-up buddy block size in bytes.
	Size uint64
	// ReqSize is the original caller-requested size in bytes.
	ReqSize uint64
}

// Stats is a point-in-time snapshot of allocator accounting and
// fragmentation metrics.
type Stats struct {
	TotalBytes            uint64
	MinBlockBytes         uint64
	MaxOrder              int
	LiveBlocks            int
	AllocatedBytes        uint64
	RequestedBytes        uint64
	FreeBytes             uint64
	InternalFragmentBytes uint64
	LargestFreeBlockBytes uint64
	FreeBlockCount        int
	// ExternalFragmentRatio is 1 - LargestFreeBlockBytes/FreeBytes. It is 0
	// when no memory is free. Values close to 1 mean free memory exists but
	// is split into small holes that cannot satisfy large order requests.
	ExternalFragmentRatio float64
	OrderFreeCounts       []int
	OrderAllocCounts      []int
	AllocCalls            uint64
	FreeCalls             uint64
	CoalesceMerges        uint64
}

// Allocator is a concurrency-safe buddy allocator over a simulated
// contiguous byte address range.
type Allocator struct {
	mu sync.Mutex

	minBlock uint64
	maxOrder int
	total    uint64

	// free[o] holds the start addresses of maximal free blocks of order o.
	free []map[uint64]struct{}
	// alloc maps a live block start address to its order.
	alloc map[uint64]int
	// req maps a live block start address to the requested size.
	req map[uint64]uint64

	allocatedBytes uint64
	requestedBytes uint64
	allocCalls     uint64
	freeCalls      uint64
	coalesceMerges uint64
}

// New creates a buddy pool. TotalBytes and MinBlockBytes must be positive
// powers of two with MinBlockBytes <= TotalBytes, so that
// TotalBytes/MinBlockBytes == 2^MaxOrder.
func New(totalBytes, minBlockBytes uint64) (*Allocator, error) {
	if totalBytes == 0 || !isPowerOfTwo(totalBytes) {
		return nil, fmt.Errorf("%w: %d", ErrInvalidTotal, totalBytes)
	}
	if minBlockBytes == 0 || !isPowerOfTwo(minBlockBytes) {
		return nil, fmt.Errorf("%w: %d", ErrInvalidMinBlock, minBlockBytes)
	}
	if minBlockBytes > totalBytes {
		return nil, fmt.Errorf("%w: min=%d total=%d", ErrMinBlockTooBig, minBlockBytes, totalBytes)
	}
	maxOrder := bits.Len64(totalBytes/minBlockBytes) - 1

	a := &Allocator{
		minBlock: minBlockBytes,
		maxOrder: maxOrder,
		total:    totalBytes,
		alloc:    make(map[uint64]int),
		req:      make(map[uint64]uint64),
	}
	a.free = make([]map[uint64]struct{}, maxOrder+1)
	for order := range a.free {
		a.free[order] = make(map[uint64]struct{})
	}
	// The whole pool starts as one maximal free block of maxOrder at 0.
	a.free[maxOrder][0] = struct{}{}
	return a, nil
}

func isPowerOfTwo(x uint64) bool { return x != 0 && x&(x-1) == 0 }

// MinBlockSize returns the leaf block size in bytes.
func (a *Allocator) MinBlockSize() uint64 { return a.minBlock }

// MaxOrder returns the largest supported order (the whole pool).
func (a *Allocator) MaxOrder() int { return a.maxOrder }

// TotalSize returns the managed pool size in bytes.
func (a *Allocator) TotalSize() uint64 { return a.total }

// BlockSize returns the byte size of a block of the given order.
func (a *Allocator) BlockSize(order int) uint64 { return a.minBlock << order }

func (a *Allocator) blockSize(order int) uint64 { return a.minBlock << order }

// OrderForSize returns the smallest order o such that
// MinBlockBytes*2^o >= size. It is the order that Allocate uses for size.
func OrderForSize(size, minBlockBytes uint64) int {
	if size == 0 || minBlockBytes == 0 {
		return 0
	}
	units := (size-1)/minBlockBytes + 1
	if units <= 1 {
		return 0
	}
	return bits.Len64(units - 1)
}

func (a *Allocator) orderForSize(size uint64) int {
	return OrderForSize(size, a.minBlock)
}

// Allocate reserves a contiguous block capable of holding size bytes and
// returns its offset. It returns ErrNoContiguous when no free block of the
// required order (or a larger splittable order) exists, which can be caused
// by either exhaustion or external fragmentation.
func (a *Allocator) Allocate(size uint64) (uint64, error) {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.allocateLocked(size)
}

func (a *Allocator) allocateLocked(size uint64) (uint64, error) {
	if size == 0 {
		return 0, ErrZeroSize
	}
	k := a.orderForSize(size)
	if k > a.maxOrder {
		return 0, fmt.Errorf("%w: size=%d needs order %d, max order %d", ErrTooLarge, size, k, a.maxOrder)
	}

	// Find the smallest order >= k that currently holds a free block.
	order := k
	for order <= a.maxOrder && len(a.free[order]) == 0 {
		order++
	}
	if order > a.maxOrder {
		return 0, fmt.Errorf("%w: size=%d order=%d", ErrNoContiguous, size, k)
	}

	var addr uint64
	for candidate := range a.free[order] {
		addr = candidate
		break
	}
	delete(a.free[order], addr)

	// Split the selected order-o block down to order k. The lower half keeps
	// address `addr`; every upper sibling is parked in the next lower list.
	for o := order; o > k; o-- {
		sibling := addr + a.blockSize(o-1)
		a.free[o-1][sibling] = struct{}{}
	}

	a.alloc[addr] = k
	a.req[addr] = size
	a.allocatedBytes += a.blockSize(k)
	a.requestedBytes += size
	a.allocCalls++
	return addr, nil
}

// Free releases the block previously returned by Allocate at addr and
// recursively coalesces adjacent free buddies. It returns ErrNotAllocated if
// addr is not a live allocation start.
func (a *Allocator) Free(addr uint64) error {
	a.mu.Lock()
	defer a.mu.Unlock()

	order, ok := a.alloc[addr]
	if !ok {
		return fmt.Errorf("%w: addr=%d", ErrNotAllocated, addr)
	}
	delete(a.alloc, addr)
	requested := a.req[addr]
	delete(a.req, addr)

	a.allocatedBytes -= a.blockSize(order)
	a.requestedBytes -= requested
	a.freeCalls++

	a.free[order][addr] = struct{}{}
	a.coalesceLocked(addr, order)
	return nil
}

// coalesceLocked merges the just-freed block with its same-order buddy when
// that buddy is free, then recurses on the merged parent. The caller holds
// a.mu.
func (a *Allocator) coalesceLocked(addr uint64, order int) {
	if order >= a.maxOrder {
		return
	}
	// A block of order o is aligned to BlockSize(o); XOR with that size
	// flips the buddy-selection bit and yields the sibling address.
	buddy := addr ^ a.blockSize(order)
	if _, free := a.free[order][buddy]; !free {
		return
	}

	delete(a.free[order], buddy)
	delete(a.free[order], addr)

	merged := addr
	if buddy < merged {
		merged = buddy
	}
	a.coalesceMerges++
	a.free[order+1][merged] = struct{}{}

	a.coalesceLocked(merged, order+1)
}

// Allocation returns a sorted snapshot of all live blocks.
func (a *Allocator) Allocations() []Allocation {
	a.mu.Lock()
	defer a.mu.Unlock()
	out := make([]Allocation, 0, len(a.alloc))
	for addr, order := range a.alloc {
		out = append(out, Allocation{
			Addr:    addr,
			Order:   order,
			Size:    a.blockSize(order),
			ReqSize: a.req[addr],
		})
	}
	sort.Slice(out, func(i, j int) bool { return out[i].Addr < out[j].Addr })
	return out
}

// Lookup returns the live allocation starting at addr.
func (a *Allocator) Lookup(addr uint64) (Allocation, bool) {
	a.mu.Lock()
	defer a.mu.Unlock()
	order, ok := a.alloc[addr]
	if !ok {
		return Allocation{}, false
	}
	return Allocation{Addr: addr, Order: order, Size: a.blockSize(order), ReqSize: a.req[addr]}, true
}

// Stats returns a consistent snapshot of accounting and fragmentation.
func (a *Allocator) Stats() Stats {
	a.mu.Lock()
	defer a.mu.Unlock()
	return a.statsLocked()
}

func (a *Allocator) statsLocked() Stats {
	s := Stats{
		TotalBytes:       a.total,
		MinBlockBytes:    a.minBlock,
		MaxOrder:         a.maxOrder,
		LiveBlocks:       len(a.alloc),
		AllocatedBytes:   a.allocatedBytes,
		RequestedBytes:   a.requestedBytes,
		OrderFreeCounts:  make([]int, a.maxOrder+1),
		OrderAllocCounts: make([]int, a.maxOrder+1),
		AllocCalls:       a.allocCalls,
		FreeCalls:        a.freeCalls,
		CoalesceMerges:   a.coalesceMerges,
	}

	var freeBytes, largestFree uint64
	freeCount := 0
	for order, set := range a.free {
		s.OrderFreeCounts[order] = len(set)
		blockBytes := a.blockSize(order)
		freeCount += len(set)
		freeBytes += uint64(len(set)) * blockBytes
		if len(set) > 0 && blockBytes > largestFree {
			largestFree = blockBytes
		}
	}
	for _, order := range a.alloc {
		s.OrderAllocCounts[order]++
	}

	s.FreeBytes = freeBytes
	s.FreeBlockCount = freeCount
	s.LargestFreeBlockBytes = largestFree
	s.InternalFragmentBytes = a.allocatedBytes - a.requestedBytes
	if freeBytes > 0 {
		s.ExternalFragmentRatio = 1 - float64(largestFree)/float64(freeBytes)
	}
	return s
}

// Clone returns a deep copy of the allocator state. Clones are used by the
// admission planner to dry-run preemption plans without mutating the live
// pool. The clone has its own mutex and counters.
func (a *Allocator) Clone() *Allocator {
	a.mu.Lock()
	defer a.mu.Unlock()

	c := &Allocator{
		minBlock:       a.minBlock,
		maxOrder:       a.maxOrder,
		total:          a.total,
		alloc:          make(map[uint64]int, len(a.alloc)),
		req:            make(map[uint64]uint64, len(a.req)),
		allocatedBytes: a.allocatedBytes,
		requestedBytes: a.requestedBytes,
		allocCalls:     a.allocCalls,
		freeCalls:      a.freeCalls,
		coalesceMerges: a.coalesceMerges,
	}
	c.free = make([]map[uint64]struct{}, a.maxOrder+1)
	for order, set := range a.free {
		c.free[order] = make(map[uint64]struct{}, len(set))
		for addr := range set {
			c.free[order][addr] = struct{}{}
		}
	}
	for addr, order := range a.alloc {
		c.alloc[addr] = order
	}
	for addr, requested := range a.req {
		c.req[addr] = requested
	}
	return c
}

// Verify checks the internal invariants of the pool: alignment and range of
// every block, disjoint live/free intervals (zero address overlap), buddy
// coalescing state, and byte accounting. It is intended for tests and
// runtime self-checks.
func (a *Allocator) Verify() error {
	a.mu.Lock()
	defer a.mu.Unlock()

	type interval struct {
		start, end uint64
		kind       string
	}
	var intervals []interval

	checkBlock := func(addr uint64, order int, kind string) error {
		if order < 0 || order > a.maxOrder {
			return fmt.Errorf("%s block at %d has invalid order %d", kind, addr, order)
		}
		size := a.blockSize(order)
		if addr%size != 0 {
			return fmt.Errorf("%s block at %d (order %d, size %d) is not aligned", kind, addr, order, size)
		}
		if addr+size > a.total || addr+size < addr {
			return fmt.Errorf("%s block at %d (size %d) escapes pool of %d", kind, addr, size, a.total)
		}
		intervals = append(intervals, interval{addr, addr + size, kind})
		return nil
	}

	for addr, order := range a.alloc {
		if err := checkBlock(addr, order, "allocated"); err != nil {
			return err
		}
	}
	for order, set := range a.free {
		size := a.blockSize(order)
		for addr := range set {
			if err := checkBlock(addr, order, "free"); err != nil {
				return err
			}
			// Coalescing invariant: two free buddy blocks of the same order
			// must not both be present.
			if order < a.maxOrder {
				buddy := addr ^ size
				if _, buddyFree := a.free[order][buddy]; buddyFree {
					return fmt.Errorf("uncoalesced free buddies at %d and %d (order %d)", addr, buddy, order)
				}
			}
		}
	}

	sort.Slice(intervals, func(i, j int) bool {
		if intervals[i].start != intervals[j].start {
			return intervals[i].start < intervals[j].start
		}
		return intervals[i].end < intervals[j].end
	})
	for i := 1; i < len(intervals); i++ {
		prev, cur := intervals[i-1], intervals[i]
		if cur.start < prev.end {
			return fmt.Errorf("address overlap: [%d,%d) %s and [%d,%d) %s",
				prev.start, prev.end, prev.kind, cur.start, cur.end, cur.kind)
		}
	}

	var allocBytes, requestedBytes uint64
	for addr, order := range a.alloc {
		allocBytes += a.blockSize(order)
		requestedBytes += a.req[addr]
	}
	var freeBytes uint64
	for order, set := range a.free {
		freeBytes += uint64(len(set)) * a.blockSize(order)
	}
	if allocBytes != a.allocatedBytes {
		return fmt.Errorf("allocated accounting mismatch: blocks=%d counter=%d", allocBytes, a.allocatedBytes)
	}
	if requestedBytes != a.requestedBytes {
		return fmt.Errorf("requested accounting mismatch: blocks=%d counter=%d", requestedBytes, a.requestedBytes)
	}
	if allocBytes+freeBytes != a.total {
		return fmt.Errorf("byte accounting mismatch: allocated=%d free=%d total=%d", allocBytes, freeBytes, a.total)
	}
	if requestedBytes > allocBytes {
		return fmt.Errorf("requested bytes %d exceed rounded block bytes %d", requestedBytes, allocBytes)
	}
	return nil
}
