package deltamain

import "sync"

// bitmapWord is the machine-sized word used by the packed delete bitmap.
const bitmapWord = 64

// DeleteBitmap is the per-layer delete bitvector.
//
// Every store layer (Main column segment, frozen Delta1 and active Delta2)
// owns its own bitmap indexed by the immutable row position inside that
// layer. A set bit means that the row at that position is a logical
// tombstone. The bitmap keeps a side channel recording the logical
// transaction timestamp at which each row was deleted; the unified
// visibility rule needs that timestamp to honour snapshot isolation for
// readers whose read watermark is below the delete.
//
// Bitmaps are the only mutable part of a frozen layer: once Delta1 is
// frozen its row data never changes, but deletes issued by later
// transactions must still be reflected without copying the layer.
type DeleteBitmap struct {
	mu       sync.RWMutex
	bits     []uint64
	deleteTS []int64
}

// NewDeleteBitmap preallocates a bitmap capable of marking n positions.
func NewDeleteBitmap(n int) *DeleteBitmap {
	if n < 0 {
		n = 0
	}
	words := (n + bitmapWord - 1) / bitmapWord
	return &DeleteBitmap{
		bits:     make([]uint64, words),
		deleteTS: make([]int64, n),
	}
}

// ensure grows the backing arrays so that position pos is addressable.
// The caller must hold b.mu (Mark does), or must provide equivalent
// external synchronization (DeltaLayer.Append holds the layer lock).
func (b *DeleteBitmap) ensure(pos int) {
	need := pos + 1
	if len(b.deleteTS) >= need {
		return
	}
	words := (need + bitmapWord - 1) / bitmapWord
	if words > len(b.bits) {
		grown := make([]uint64, words)
		copy(grown, b.bits)
		b.bits = grown
	}
	grown := make([]int64, need)
	copy(grown, b.deleteTS)
	b.deleteTS = grown
}

// growTo expands the bitmap to at least need positions. It is used by
// delta appends under the layer lock before a new row becomes visible,
// keeping all later bitmap reads lock-compatible with concurrent scans.
func (b *DeleteBitmap) growTo(need int) {
	b.mu.Lock()
	defer b.mu.Unlock()
	if len(b.deleteTS) >= need {
		return
	}
	words := (need + bitmapWord - 1) / bitmapWord
	if words > len(b.bits) {
		grown := make([]uint64, words)
		copy(grown, b.bits)
		b.bits = grown
	}
	grown := make([]int64, need)
	copy(grown, b.deleteTS)
	b.deleteTS = grown
}

// Mark records the row at pos as deleted at logical timestamp ts.
// Marking an already deleted position is idempotent and keeps the
// earliest delete timestamp, which is what a historical snapshot sees.
func (b *DeleteBitmap) Mark(pos int, ts int64) {
	b.mu.Lock()
	defer b.mu.Unlock()
	b.ensure(pos)
	if b.deleteTS[pos] == 0 || ts < b.deleteTS[pos] {
		b.deleteTS[pos] = ts
	}
	b.bits[pos/bitmapWord] |= 1 << uint(pos%bitmapWord)
}

// IsDeleted reports whether the row currently carries a tombstone.
func (b *DeleteBitmap) IsDeleted(pos int) bool {
	b.mu.RLock()
	defer b.mu.RUnlock()
	if pos < 0 || pos >= len(b.deleteTS) {
		return false
	}
	return b.bits[pos/bitmapWord]&(1<<uint(pos%bitmapWord)) != 0
}

// deleteAt reports the delete timestamp of a row, or 0 when it is alive.
func (b *DeleteBitmap) deleteAt(pos int) int64 {
	b.mu.RLock()
	defer b.mu.RUnlock()
	if pos < 0 || pos >= len(b.deleteTS) {
		return 0
	}
	return b.deleteTS[pos]
}

// Snapshot returns an immutable point-in-time copy of the bitmap.
//
// The snapshot is used by the background merge so that the heavy column
// build reads a stable tombstone set without holding any write-blocking
// lock. A concurrent delete arriving afterwards cannot mutate the copy.
func (b *DeleteBitmap) Snapshot() BitmapSnapshot {
	b.mu.RLock()
	defer b.mu.RUnlock()
	s := BitmapSnapshot{
		bits:     make([]uint64, len(b.bits)),
		deleteTS: make([]int64, len(b.deleteTS)),
	}
	copy(s.bits, b.bits)
	copy(s.deleteTS, b.deleteTS)
	return s
}

// BitmapSnapshot is an immutable copy of a DeleteBitmap.
type BitmapSnapshot struct {
	bits     []uint64
	deleteTS []int64
}

// IsDeleted reports whether pos was marked at the time the snapshot was
// taken.
func (s BitmapSnapshot) IsDeleted(pos int) bool {
	if pos < 0 || pos >= len(s.deleteTS) {
		return false
	}
	return s.bits[pos/bitmapWord]&(1<<uint(pos%bitmapWord)) != 0
}

// DeleteAt returns the logical delete timestamp recorded for pos, or 0.
func (s BitmapSnapshot) DeleteAt(pos int) int64 {
	if pos < 0 || pos >= len(s.deleteTS) {
		return 0
	}
	return s.deleteTS[pos]
}

// Len returns the number of positions covered by the snapshot.
func (s BitmapSnapshot) Len() int { return len(s.deleteTS) }
