package rpcgssv3

import (
	"fmt"
	"sync"
)

// DefaultWindowWidth is the default sliding replay window size in sequence
// numbers (RFC 2203 implementations commonly use 32..128).
const DefaultWindowWidth = 64

// ReplayWindow is a per-handle sliding bitmap anti-replay window.
//
// Bit k (0 <= k < width) records whether sequence (high - k) has been seen,
// where high is the greatest sequence number accepted so far. Sequences at
// or below (high-width) are outside the window lower bound and rejected as
// ErrSeqTooOld; bits already set produce ErrSeqReplayed.
//
// The zero value is not usable; construct with NewReplayWindow.
type ReplayWindow struct {
	mu     sync.Mutex
	width  int
	words  []uint64
	high   uint32
	inited bool
}

// NewReplayWindow creates a window covering width sequence numbers. A
// non-positive width selects DefaultWindowWidth.
func NewReplayWindow(width int) *ReplayWindow {
	if width <= 0 {
		width = DefaultWindowWidth
	}
	return &ReplayWindow{
		width: width,
		words: make([]uint64, (width+63)/64),
	}
}

// Width returns the configured window width.
func (w *ReplayWindow) Width() int { return w.width }

// High returns the highest accepted sequence number (0 before first check).
func (w *ReplayWindow) High() uint32 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.high
}

// Reset clears all state.
func (w *ReplayWindow) Reset() {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.words = make([]uint64, (w.width+63)/64)
	w.high = 0
	w.inited = false
}

func (w *ReplayWindow) bitIndex(offset int) (word, bit uint) {
	return uint(offset / 64), uint(offset % 64)
}

func (w *ReplayWindow) get(offset int) bool {
	word, bit := w.bitIndex(offset)
	return w.words[word]&(uint64(1)<<bit) != 0
}

func (w *ReplayWindow) set(offset int) {
	word, bit := w.bitIndex(offset)
	w.words[word] |= uint64(1) << bit
}

func (w *ReplayWindow) clear(offset int) {
	word, bit := w.bitIndex(offset)
	w.words[word] &^= uint64(1) << bit
}

// shiftForward moves every recorded bit from offset k to k+delta (the window
// high advanced by delta). Bits beyond width are dropped.
func (w *ReplayWindow) shiftForward(delta int) {
	if delta >= w.width {
		for i := range w.words {
			w.words[i] = 0
		}
		return
	}
	// Move bits from high offsets down... i.e. offset k -> k+delta. Process
	// from the largest offset downward so moves do not overwrite unread bits.
	for k := w.width - 1; k >= 0; k-- {
		if w.get(k) {
			w.clear(k)
			newOffset := k + delta
			// Bits that slide past the window lower bound are dropped.
			if newOffset < w.width {
				w.set(newOffset)
			}
		}
	}
}

// CheckAndUpdate validates seq against the window and, on success, records
// it. It returns ErrSeqReplayed for duplicates and ErrSeqTooOld for sequences
// below the window lower bound. The MAXSEQ range check is the caller's
// responsibility (ValidateSequence).
func (w *ReplayWindow) CheckAndUpdate(seq uint32) error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if !w.inited {
		w.high = seq
		w.inited = true
		w.set(0)
		return nil
	}

	// Sequence space is bounded by MAXSEQ (0x80000000) and real clients
	// start near zero, so signed distance is safe. We still compute modularly
	// to keep the arithmetic honest.
	delta := int64(seq) - int64(w.high)

	switch {
	case delta > 0:
		w.shiftForward(int(delta))
		w.high = seq
		w.set(0)
		return nil
	case delta == 0:
		if w.get(0) {
			return fmt.Errorf("%w: seq_num=%d already accepted", ErrSeqReplayed, seq)
		}
		w.set(0)
		return nil
	default:
		offset := int(-delta) // high - seq
		if offset >= w.width {
			return fmt.Errorf("%w: seq_num=%d is %d behind high=%d (window=%d)",
				ErrSeqTooOld, seq, offset, w.high, w.width)
		}
		if w.get(offset) {
			return fmt.Errorf("%w: seq_num=%d within window at offset %d",
				ErrSeqReplayed, seq, offset)
		}
		w.set(offset)
		return nil
	}
}

// Contains reports whether seq is recorded in the current window.
func (w *ReplayWindow) Contains(seq uint32) bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	if !w.inited {
		return false
	}
	if seq > w.high {
		return false
	}
	offset := int(w.high - seq)
	if offset >= w.width {
		return false
	}
	return w.get(offset)
}

// WindowBounds returns the inclusive [low, high] sequence range covered by
// the bitmap (low may be <= 0 for early sequences).
func (w *ReplayWindow) WindowBounds() (low, high uint32, ok bool) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if !w.inited {
		return 0, 0, false
	}
	high = w.high
	if int(high) >= w.width-1 {
		low = high - uint32(w.width-1)
	} else {
		low = 0
	}
	return low, high, true
}
