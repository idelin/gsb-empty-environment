package morsel

import (
	"bytes"
	"encoding/binary"
	"fmt"
	"sync"
	"sync/atomic"
)

// memBlockBytes is the granularity at which stores reserve memory from
// the BufferManager.
const memBlockBytes = 4096

// entryOverhead is the accounted per-key map overhead in bytes.
const entryOverhead = 48

// ValueCodec describes how a partition value is merged, sized and
// serialized for spilling.
type ValueCodec[V any] struct {
	// Merge folds src into dst (used by Combine and by spill read-back).
	Merge func(dst *V, src V)
	// Size returns the accounted bytes of one value (excluding key and
	// map overhead).
	Size   func(v V) int64
	Encode func(w *bytes.Buffer, k int64, v V)
	Decode func(r *bytes.Reader) (k int64, v V, err error)
}

func putVarint(w *bytes.Buffer, x int64) {
	var b [binary.MaxVarintLen64]byte
	n := binary.PutVarint(b[:], x)
	w.Write(b[:n])
}

func hashKey(k int64) uint64 {
	x := uint64(k)
	x ^= x >> 33
	x *= 0xff51afd7ed558ccd
	x ^= x >> 33
	return x
}

// partition is one independently lockable, spillable hash partition.
type partition[V any] struct {
	mu      sync.Mutex
	m       map[int64]V
	spilled bool
	blocks  []string
	bytes   int64
}

// PartitionedStore is a hash-partitioned, memory-accounted, spillable
// table. It is the shared machinery behind HashAggregate and the
// HashJoin build side.
//
// Locking discipline: partition locks may be held while reserving memory
// (resMu, then BufferManager locks may be taken underneath). Eviction
// therefore only ever uses TryLock on partitions, which keeps the
// Reserve -> Evict -> Release cycle deadlock-free.
type PartitionedStore[V any] struct {
	name   string
	bm     *BufferManager
	bs     BlockStore
	codec  ValueCodec[V]
	parts  []*partition[V]
	nparts int
	pri    int

	seq         int64
	evictCursor int64
	spills      int64

	resMu    sync.Mutex
	reserved int64
	used     int64

	unregister func()
	closeOnce  sync.Once
}

var storeSeq int64

// NewPartitionedStore creates and registers a spillable store with nparts
// partitions. priority is the spill priority (higher spills first).
func NewPartitionedStore[V any](name string, bm *BufferManager, bs BlockStore, nparts, priority int, codec ValueCodec[V]) *PartitionedStore[V] {
	if nparts < 1 {
		nparts = 1
	}
	id := atomic.AddInt64(&storeSeq, 1)
	s := &PartitionedStore[V]{
		name:   fmt.Sprintf("%s-%d", name, id),
		bm:     bm,
		bs:     bs,
		codec:  codec,
		nparts: nparts,
		pri:    priority,
	}
	s.parts = make([]*partition[V], nparts)
	for i := range s.parts {
		s.parts[i] = &partition[V]{}
	}
	s.unregister = bm.Register(s)
	return s
}

// NumParts returns the partition count.
func (s *PartitionedStore[V]) NumParts() int { return s.nparts }

// PartOf maps a key to its partition index.
func (s *PartitionedStore[V]) PartOf(k int64) int {
	return int(hashKey(k) % uint64(s.nparts))
}

// SpillCount returns how many partitions have been spilled so far.
func (s *PartitionedStore[V]) SpillCount() int64 { return atomic.LoadInt64(&s.spills) }

// SpillPriority implements Spillable.
func (s *PartitionedStore[V]) SpillPriority() int { return s.pri }

// Add merges v into the entry for k, growing the memory accounting.
func (s *PartitionedStore[V]) Add(k int64, v V) error {
	p := s.parts[s.PartOf(k)]
	p.mu.Lock()
	defer p.mu.Unlock()
	var delta int64
	if ex, ok := p.m[k]; ok {
		s.codec.Merge(&ex, v)
		p.m[k] = ex
		delta = s.codec.Size(v)
	} else {
		if p.m == nil {
			p.m = make(map[int64]V)
		}
		p.m[k] = v
		delta = entryOverhead + s.codec.Size(v)
	}
	p.bytes += delta
	return s.reserve(delta)
}

// MergeFrom folds every partition of src into the matching partition of
// s, reading back spilled source partitions as needed and releasing the
// source memory afterwards.
func (s *PartitionedStore[V]) MergeFrom(src *PartitionedStore[V]) error {
	for i := range s.parts {
		sp := src.parts[i]
		sp.mu.Lock()
		if err := src.loadLocked(sp); err != nil {
			sp.mu.Unlock()
			return err
		}
		dp := s.parts[i]
		dp.mu.Lock()
		var delta int64
		if len(sp.m) > 0 && dp.m == nil {
			dp.m = make(map[int64]V, len(sp.m))
		}
		for k, v := range sp.m {
			if ex, ok := dp.m[k]; ok {
				s.codec.Merge(&ex, v)
				dp.m[k] = ex
				delta += s.codec.Size(v)
			} else {
				dp.m[k] = v
				delta += entryOverhead + s.codec.Size(v)
			}
		}
		dp.bytes += delta
		err := s.reserve(delta)
		dp.mu.Unlock()
		b := sp.bytes
		sp.m = nil
		sp.bytes = 0
		sp.mu.Unlock()
		if b > 0 {
			src.release(b)
		}
		if err != nil {
			return err
		}
	}
	return nil
}

// Pin locks partition idx (loading it back from the BlockStore when it
// was spilled) and returns it together with its live map. The caller must
// call Unpin when done; while pinned the partition cannot be evicted.
func (s *PartitionedStore[V]) Pin(idx int) (*partition[V], map[int64]V, error) {
	p := s.parts[idx]
	p.mu.Lock()
	if err := s.loadLocked(p); err != nil {
		p.mu.Unlock()
		return nil, nil, err
	}
	return p, p.m, nil
}

// Unpin releases a partition acquired with Pin.
func (s *PartitionedStore[V]) Unpin(p *partition[V]) { p.mu.Unlock() }

// ReleasePartition drops the in-memory content of a pinned partition and
// frees its accounted memory. Must be called instead of Unpin when the
// caller is done with the partition for good (e.g. during Finalize).
func (s *PartitionedStore[V]) ReleasePartition(p *partition[V]) {
	b := p.bytes
	p.m = nil
	p.bytes = 0
	p.mu.Unlock()
	if b > 0 {
		s.release(b)
	}
}

// Evict implements Spillable: it serializes whole partitions to the
// BlockStore, largest first, until at least need bytes are freed.
func (s *PartitionedStore[V]) Evict(need int64) int64 {
	var freed int64
	n := len(s.parts)
	start := int(atomic.AddInt64(&s.evictCursor, 1)) % n
	for off := 0; off < n && freed < need; off++ {
		p := s.parts[(start+off)%n]
		if !p.mu.TryLock() {
			continue
		}
		if len(p.m) == 0 {
			p.mu.Unlock()
			continue
		}
		var buf bytes.Buffer
		for k, v := range p.m {
			s.codec.Encode(&buf, k, v)
		}
		id := fmt.Sprintf("%s-b%d", s.name, atomic.AddInt64(&s.seq, 1))
		if err := s.bs.Write(id, buf.Bytes()); err != nil {
			p.mu.Unlock()
			continue
		}
		b := p.bytes
		p.blocks = append(p.blocks, id)
		p.spilled = true
		p.m = nil
		p.bytes = 0
		p.mu.Unlock()
		if b > 0 {
			s.release(b)
			freed += b
			atomic.AddInt64(&s.spills, 1)
		}
	}
	return freed
}

// loadLocked reads back all spilled blocks of p into its in-memory map.
// p.mu must be held.
func (s *PartitionedStore[V]) loadLocked(p *partition[V]) error {
	if !p.spilled {
		return nil
	}
	if p.m == nil {
		p.m = make(map[int64]V)
	}
	var loaded int64
	for _, id := range p.blocks {
		data, err := s.bs.Read(id)
		if err != nil {
			return err
		}
		r := bytes.NewReader(data)
		for r.Len() > 0 {
			k, v, err := s.codec.Decode(r)
			if err != nil {
				return err
			}
			if ex, ok := p.m[k]; ok {
				s.codec.Merge(&ex, v)
				p.m[k] = ex
				loaded += s.codec.Size(v)
			} else {
				p.m[k] = v
				loaded += entryOverhead + s.codec.Size(v)
			}
		}
		_ = s.bs.Delete(id)
	}
	p.blocks = nil
	p.spilled = false
	p.bytes += loaded
	return s.reserve(loaded)
}

// reserve accounts n more used bytes, reserving memory from the
// BufferManager in memBlockBytes chunks. It never holds resMu while
// calling into the BufferManager, so a synchronous Evict triggered by
// Reserve cannot self-deadlock.
func (s *PartitionedStore[V]) reserve(n int64) error {
	s.resMu.Lock()
	s.used += n
	need := s.used - s.reserved
	s.resMu.Unlock()
	for need > 0 {
		if err := s.bm.Reserve(memBlockBytes); err != nil {
			return err
		}
		s.resMu.Lock()
		s.reserved += memBlockBytes
		need = s.used - s.reserved
		s.resMu.Unlock()
	}
	return nil
}

// release accounts n fewer used bytes, handing whole blocks back to the
// BufferManager.
func (s *PartitionedStore[V]) release(n int64) {
	s.resMu.Lock()
	s.used -= n
	for s.reserved-s.used >= memBlockBytes && s.reserved > 0 {
		s.reserved -= memBlockBytes
		s.resMu.Unlock()
		s.bm.Release(memBlockBytes)
		s.resMu.Lock()
	}
	s.resMu.Unlock()
}

// Close unregisters the store, deletes all remaining spilled blocks and
// releases all reserved memory. It is idempotent and is the Abort path
// used for cancellation cleanup.
func (s *PartitionedStore[V]) Close() {
	s.closeOnce.Do(func() {
		s.unregister()
		for _, p := range s.parts {
			p.mu.Lock()
			for _, id := range p.blocks {
				_ = s.bs.Delete(id)
			}
			p.blocks = nil
			p.m = nil
			p.bytes = 0
			p.spilled = false
			p.mu.Unlock()
		}
		s.resMu.Lock()
		rem := s.reserved
		s.reserved = 0
		s.used = 0
		s.resMu.Unlock()
		if rem > 0 {
			s.bm.Release(rem)
		}
	})
}
