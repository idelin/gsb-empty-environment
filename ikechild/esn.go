package ikechild

import "sync"

// Verdict is the anti-replay decision for one incoming sequence number.
type Verdict uint8

const (
	// VerdictAccept means the sequence number is new and inside the window.
	VerdictAccept Verdict = iota
	// VerdictReplay means the exact sequence number was already accepted.
	VerdictReplay
	// VerdictStale means the sequence number falls behind the replay window.
	VerdictStale
)

// String returns a stable textual verdict name.
func (v Verdict) String() string {
	switch v {
	case VerdictAccept:
		return "accept"
	case VerdictReplay:
		return "replay"
	case VerdictStale:
		return "stale"
	default:
		return "unknown"
	}
}

// DefaultESNWindow is the default anti-replay window width (RFC 4303 allows
// the receiver to choose the window size; 64 matches common gateway defaults).
const DefaultESNWindow = 64

// ESNWindow is a concurrency-safe 64-bit Extended Sequence Number replay
// window (RFC 4303).
//
// Only the low 32 bits of the sequence number are carried on the wire. The
// high 32 bits are inferred from the highest accepted full sequence number
// (the anchor) and the window width using the standard wrap-disambiguation
// rule:
//
//   - if wireLow is ahead of anchorLow by more than W, the packet belongs to
//     the previous 2^32 epoch (a delayed old-epoch packet);
//   - if wireLow is behind anchorLow by at least W, the packet belongs to the
//     next 2^32 epoch (the sender just wrapped);
//   - otherwise the high bits equal the anchor's high bits.
//
// A bitmap anchored at the highest accepted sequence records which offsets in
// the last W sequence numbers have already been seen.
type ESNWindow struct {
	mu       sync.Mutex
	size     uint64
	words    []uint64
	anchor   uint64
	anchored bool

	accepted uint64
	replays  uint64
	stale    uint64
}

// NewESNWindow creates a window of the given width. A non-positive size uses
// DefaultESNWindow; sizes above 1<<20 are clamped to keep allocation bounded.
func NewESNWindow(windowSize int) *ESNWindow {
	if windowSize <= 0 {
		windowSize = DefaultESNWindow
	}
	if windowSize > 1<<20 {
		windowSize = 1 << 20
	}
	size := uint64(windowSize)
	return &ESNWindow{
		size:  size,
		words: make([]uint64, (size+63)/64),
	}
}

// InferESN recovers the full 64-bit sequence number from a wire low-32 value.
// anchor is the highest fully-known accepted sequence number and windowSize
// the replay window width. It is exported for testing and for daemons that
// implement their own bitmap storage.
func InferESN(wireLow uint32, anchor uint64, windowSize uint64) uint64 {
	anchorLow := uint32(anchor)
	high := int64(anchor >> 32)
	switch {
	case wireLow > anchorLow:
		if uint64(wireLow-anchorLow) > windowSize {
			high--
		}
	case wireLow < anchorLow:
		if uint64(anchorLow-wireLow) >= windowSize {
			high++
		}
	}
	if high < 0 {
		high = 0
	}
	return uint64(high)<<32 | uint64(wireLow)
}

// Check evaluates one incoming wire sequence number and returns the inferred
// full 64-bit sequence number together with the verdict. The window state is
// updated only for VerdictAccept (the bitmap records the sequence and the
// anchor may advance).
func (w *ESNWindow) Check(wireLow uint32) (uint64, Verdict) {
	w.mu.Lock()
	defer w.mu.Unlock()

	if !w.anchored {
		// First observed packet: the high epoch is zero. Real senders start
		// their counter at 1; callers that need to start near a boundary can
		// drive the window from a counter seeded there, and the wrap rule
		// handles the transition.
		full := uint64(wireLow)
		w.anchor = full
		w.anchored = true
		w.setBit(0)
		w.accepted++
		return full, VerdictAccept
	}

	full := InferESN(wireLow, w.anchor, w.size)

	if full > w.anchor {
		jump := full - w.anchor
		if jump >= w.size {
			// A forward jump of at least one full window makes every recorded
			// offset obsolete; restart the bitmap at the new anchor.
			w.words = make([]uint64, len(w.words))
		} else {
			w.shiftBits(jump)
		}
		w.setBit(0)
		w.anchor = full
		w.accepted++
		return full, VerdictAccept
	}

	offset := w.anchor - full
	if offset >= w.size {
		w.stale++
		return full, VerdictStale
	}
	if w.bitSet(offset) {
		w.replays++
		return full, VerdictReplay
	}
	w.setBit(offset)
	w.accepted++
	return full, VerdictAccept
}

// WindowStats is a point-in-time copy of window counters.
type WindowStats struct {
	Size     uint64
	Anchor   uint64
	Anchored bool
	Accepted uint64
	Replayed uint64
	Stale    uint64
}

// Stats returns a consistent snapshot of the window state and counters.
func (w *ESNWindow) Stats() WindowStats {
	w.mu.Lock()
	defer w.mu.Unlock()
	return WindowStats{
		Size:     w.size,
		Anchor:   w.anchor,
		Anchored: w.anchored,
		Accepted: w.accepted,
		Replayed: w.replays,
		Stale:    w.stale,
	}
}

// Anchor returns the highest accepted full sequence number.
func (w *ESNWindow) Anchor() uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.anchor
}

// shiftBits moves every recorded bit at offset o to o+d (older offsets move
// toward higher bit indices) when the anchor advances by d.
func (w *ESNWindow) shiftBits(d uint64) {
	if d == 0 {
		return
	}
	wordShift := int(d / 64)
	bitShift := uint(d % 64)
	old := w.words
	next := make([]uint64, len(old))
	for i, word := range old {
		if word == 0 {
			continue
		}
		dst := i + wordShift
		if dst >= len(next) {
			continue
		}
		next[dst] |= word << bitShift
		if bitShift != 0 && dst+1 < len(next) {
			next[dst+1] |= word >> (64 - bitShift)
		}
	}
	w.words = next
}

func (w *ESNWindow) setBit(offset uint64) {
	w.words[offset/64] |= 1 << (offset % 64)
}

func (w *ESNWindow) bitSet(offset uint64) bool {
	return w.words[offset/64]&(1<<(offset%64)) != 0
}

// SeqCounter is a monotonic 64-bit outbound sequence generator. The wire
// carries only the low 32 bits, exactly as IPsec ESN requires.
type SeqCounter struct {
	mu   sync.Mutex
	next uint64
}

// NewSeqCounter creates a counter whose first issued full sequence number is
// start (start is forced to at least 1, matching IPsec sequence numbering).
func NewSeqCounter(start uint64) *SeqCounter {
	if start == 0 {
		start = 1
	}
	return &SeqCounter{next: start}
}

// Next returns the next full 64-bit sequence number and the 32-bit value that
// must be placed on the wire.
func (s *SeqCounter) Next() (full uint64, wireLow uint32) {
	s.mu.Lock()
	defer s.mu.Unlock()
	full = s.next
	s.next++
	return full, uint32(full)
}

// PeekNext returns the next value without consuming it (tests and diagnostics).
func (s *SeqCounter) PeekNext() uint64 {
	s.mu.Lock()
	defer s.mu.Unlock()
	return s.next
}
