package aceoscore

import (
	"math"
	"sync"
)

// DefaultReplayWindowSize is the RFC 8613-style sliding window width in
// sequence numbers (32 is the common OSCORE default; 64 gives a wider margin).
const DefaultReplayWindowSize = 64

// MaxReplayWindowSize bounds the bitmap allocation.
const MaxReplayWindowSize = 1 << 20

// ReplayWindow is a sliding bitmap anti-replay window for OSCORE Partial IV
// (sender sequence number) values of a single security context's Recipient
// Context (RFC 8613 §3.2.2).
//
// Bit coordinate: bit d (0 <= d < size) records whether sequence number
// high-d has been consumed, where high is the largest accepted sequence.
// Sequences older than high-size+1 are outside the window and rejected;
// already-consumed sequences inside the window are rejected as replays.
//
// The window is safe for concurrent use.
type ReplayWindow struct {
	mu       sync.Mutex
	size     int
	words    []uint64
	high     uint64
	haveHigh bool
	// accepted counts newly accepted sequence numbers (observability/tests).
	accepted uint64
	// replays counts rejected duplicate/old attempts.
	replays uint64
}

// NewReplayWindow creates a window of the given width. Widths below 1 are
// clamped to DefaultReplayWindowSize; widths above MaxReplayWindowSize are
// clamped.
func NewReplayWindow(size int) *ReplayWindow {
	if size < 1 {
		size = DefaultReplayWindowSize
	}
	if size > MaxReplayWindowSize {
		size = MaxReplayWindowSize
	}
	return &ReplayWindow{
		size:  size,
		words: make([]uint64, (size+63)/64),
	}
}

// Size returns the window width.
func (w *ReplayWindow) Size() int {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.size
}

// HighWater returns the highest accepted sequence number and whether any
// sequence has been accepted.
func (w *ReplayWindow) HighWater() (uint64, bool) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.high, w.haveHigh
}

// Stats returns accepted and rejected counters.
func (w *ReplayWindow) Stats() (accepted, rejected uint64) {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.accepted, w.replays
}

// Reset clears all state.
func (w *ReplayWindow) Reset() {
	w.mu.Lock()
	defer w.mu.Unlock()
	w.words = make([]uint64, (w.size+63)/64)
	w.high = 0
	w.haveHigh = false
	w.accepted = 0
	w.replays = 0
}

// Accept validates and consumes a Partial IV sequence number. It returns nil
// when the sequence is fresh and now recorded, ErrReplay for a duplicate
// inside the window, or ErrOutsideWindow for a sequence that has fallen out
// of the sliding window.
func (w *ReplayWindow) Accept(seq uint64) error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if !w.haveHigh {
		w.haveHigh = true
		w.high = seq
		w.setBitLocked(0)
		w.accepted++
		return nil
	}

	if seq > w.high {
		advance := seq - w.high
		w.slideLocked(advance)
		w.high = seq
		w.setBitLocked(0)
		w.accepted++
		return nil
	}

	// seq <= high: distance behind the high-water mark.
	d := w.high - seq
	if d >= uint64(w.size) {
		w.replays++
		return wrap(ErrOutsideWindow, "Partial IV %d is %d behind high-water %d (window %d)", seq, d, w.high, w.size)
	}
	if w.bitLocked(d) {
		w.replays++
		return wrap(ErrReplay, "Partial IV %d already consumed", seq)
	}
	w.setBitLocked(d)
	w.accepted++
	return nil
}

// Contains reports whether seq has already been consumed without modifying the
// window. It returns false for sequences outside the window.
func (w *ReplayWindow) Contains(seq uint64) bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	if !w.haveHigh || seq > w.high {
		return false
	}
	d := w.high - seq
	if d >= uint64(w.size) {
		return false
	}
	return w.bitLocked(d)
}

// AcceptPartialIV is a convenience wrapper accepting an encoded Partial IV.
func (w *ReplayWindow) AcceptPartialIV(piv []byte) error {
	seq, err := DecodePartialIV(piv)
	if err != nil {
		return err
	}
	return w.Accept(seq)
}

func (w *ReplayWindow) bitLocked(d uint64) bool {
	word := d / 64
	bit := d % 64
	if int(word) >= len(w.words) {
		return false
	}
	return w.words[word]&(1<<bit) != 0
}

func (w *ReplayWindow) setBitLocked(d uint64) {
	word := d / 64
	bit := d % 64
	if int(word) >= len(w.words) {
		return
	}
	w.words[word] |= 1 << bit
}

// slideLocked shifts the bitmap toward higher offset indices by advance
// positions, dropping bits whose new index is >= size. Bit index i encodes
// "high - i"; advancing the high-water mark by `advance` moves every old
// offset i to i+advance.
func (w *ReplayWindow) slideLocked(advance uint64) {
	if advance >= uint64(w.size) {
		for i := range w.words {
			w.words[i] = 0
		}
		return
	}
	shiftWords := int(advance / 64)
	shiftBits := uint(advance % 64)
	old := w.words
	next := make([]uint64, len(old))
	for i, word := range old {
		if word == 0 {
			continue
		}
		dst := i + shiftWords
		if dst < len(next) {
			next[dst] |= word << shiftBits
		}
		if shiftBits != 0 && dst+1 < len(next) {
			next[dst+1] |= word >> (64 - shiftBits)
		}
	}
	if rem := w.size % 64; rem != 0 {
		next[len(next)-1] &^= (math.MaxUint64 << rem)
	}
	w.words = next
}

// WindowBoundary describes the accepted sequence range after the current
// high-water mark: [high-size+1, high] in the non-wrapping integer domain.
func (w *ReplayWindow) Boundary() (low, high uint64, ok bool) {
	w.mu.Lock()
	defer w.mu.Unlock()
	if !w.haveHigh {
		return 0, 0, false
	}
	if w.high+1 >= uint64(w.size) {
		low = w.high - uint64(w.size) + 1
	}
	high = w.high
	return low, high, true
}
