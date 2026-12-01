// Package replay implements the data-plane anti-replay core for the tunnel
// forwarding infrastructure.
//
// Window is an RFC 6479 ("IPsec Anti-Replay Algorithm without Bit Shifting")
// style 64-bit sequence-number window backed by a power-of-two ring bitmap.
// The default window spans 2048 sequence numbers (32 uint64 words). All
// updates use constant-width bit operations: a sequence number maps directly
// to a word/bit position via masking, and advancing the high-water mark only
// clears the ring words traversed by the head (at most windowWords stores).
//
// Security model: Check is a read-only pre-AEAD freshness test. The window
// state is mutated exclusively by Commit, which the caller invokes only after
// the AEAD authentication callback has succeeded. A forged packet carrying a
// huge sequence number can therefore never advance the window or clear the
// bitmap: Commit is never reached for an authentication failure.
package replay

import (
	"errors"
	"fmt"
	"sync"
)

const (
	// DefaultWidthBits is the RFC 6479 / WireGuard-style window width:
	// 2048 bits = 32 x uint64 words.
	DefaultWidthBits = 2048
	// MinWidthBits is the smallest accepted window width.
	MinWidthBits = 2048
	// wordBits is the number of bits per bitmap word.
	wordBits = 64
	// wordShift is log2(wordBits): the within-word bit position occupies the
	// low 6 bits and the word index starts at bit 6 (RFC 6479's
	// REDUNDANT_BIT_SHIFTS is 5 for its 32-bit example).
	wordShift = 6
)

// RotationThreshold is the maximum usable counter ceiling
// (2^64 - 2^13 = 0xFFFFFFFFFFFFE000). Reaching a sequence number at or above
// this value forces key rotation: the committing generation is retired and
// refuses all further packets until Reset is called for the new generation.
const RotationThreshold uint64 = ^uint64(0) - (1<<13 - 1)

// Verdict is the pre-authentication freshness decision returned by Check.
type Verdict uint8

const (
	// VerdictAccept means the sequence number looks fresh against committed
	// state; the caller may run the AEAD callback.
	VerdictAccept Verdict = iota
	// VerdictReplay means the sequence is a duplicate, below the window, or
	// illegal (zero).
	VerdictReplay
	// VerdictRotation means the generation has hit the counter ceiling or has
	// already been retired; the old session must not be used anymore.
	VerdictRotation
)

// Outcome is the authoritative result of committing (or attempting to commit)
// an authenticated sequence number, and the outcome of a Verify run.
type Outcome uint8

const (
	// OutcomeCommitted means the sequence was newly recorded in the bitmap.
	OutcomeCommitted Outcome = iota + 1
	// OutcomeDuplicate means the authenticated sequence bit was already set.
	OutcomeDuplicate
	// OutcomeStale means the sequence fell outside the sliding window.
	OutcomeStale
	// OutcomeInvalid means the sequence number is illegal (zero).
	OutcomeInvalid
	// OutcomeRotation means the ceiling was reached: the sequence was recorded
	// and the generation is now retired; key rotation is mandatory.
	OutcomeRotation
	// OutcomeRetired means the generation was already retired by an earlier
	// ceiling crossing.
	OutcomeRetired
	// OutcomeAuthFailed means the AEAD callback failed; window state was not
	// touched.
	OutcomeAuthFailed
)

// Sentinel errors for callers that want programmatic handling.
var (
	// ErrReplay indicates a sequence rejected as replay/stale before AEAD.
	ErrReplay = errors.New("replay: sequence number is a duplicate or outside the window")
	// ErrRotationRequired indicates the counter ceiling was reached.
	ErrRotationRequired = errors.New("replay: counter threshold reached; rotate session keys")
	// ErrRetired indicates the old generation has already been retired.
	ErrRetired = errors.New("replay: session generation retired; install new keys and reset window")
)

// Authenticator is the caller-provided AEAD verification callback. It receives
// the sequence number under test and returns nil only when authentication
// (and any associated integrity check) succeeds.
type Authenticator func(seq uint64) error

// Config tunes a Window. The zero value uses the secure defaults.
type Config struct {
	// WidthBits is the ring bitmap width in bits. It must be a power of two,
	// a multiple of 64, and >= MinWidthBits. Defaults to DefaultWidthBits.
	WidthBits int
	// RotationThreshold overrides the counter ceiling. It defaults to
	// RotationThreshold (2^64 - 2^13). Tests may lower it to exercise the
	// rotation path without iterating 2^64 packets.
	RotationThreshold uint64
}

// Window is a concurrency-safe RFC 6479 ring bitmap replay window for one
// session key generation.
type Window struct {
	mu sync.Mutex

	width     uint64 // window width in bits (power of two)
	wordMask  uint64 // words-1 ring index mask
	words     int    // number of uint64 bitmap words
	threshold uint64

	// last is the highest committed authenticated sequence number. Zero means
	// no packet has been committed yet.
	last uint64
	// bitmap is the ring of words. Word/bit mapping follows RFC 6479:
	// word index = (seq >> 6) & wordMask, bit = seq & 63.
	bitmap []uint64

	// retired is set once the rotation ceiling is committed.
	retired bool

	// commits counts newly recorded sequence numbers (observability/tests).
	commits uint64
}

// New builds a Window from cfg. Invalid configuration panics because it is a
// programmer error, not a runtime condition.
func New(cfg Config) *Window {
	width := cfg.WidthBits
	if width == 0 {
		width = DefaultWidthBits
	}
	if width < MinWidthBits || width%wordBits != 0 || !isPowerOfTwo(width) {
		panic(fmt.Sprintf("replay: WidthBits must be a power of two, multiple of %d and >= %d, got %d",
			wordBits, MinWidthBits, width))
	}
	threshold := cfg.RotationThreshold
	if threshold == 0 {
		threshold = RotationThreshold
	}
	words := width / wordBits
	return &Window{
		width:     uint64(width),
		wordMask:  uint64(words - 1),
		words:     words,
		threshold: threshold,
		bitmap:    make([]uint64, words),
	}
}

// NewDefault returns the standard 2048-bit window with the production
// rotation threshold.
func NewDefault() *Window { return New(Config{}) }

func isPowerOfTwo(v int) bool { return v > 0 && v&(v-1) == 0 }

// Width returns the configured window width in bits.
func (w *Window) Width() int { return w.words * wordBits }

// Last returns the highest committed authenticated sequence number.
func (w *Window) Last() uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.last
}

// Retired reports whether the generation has crossed the rotation ceiling and
// refuses further traffic.
func (w *Window) Retired() bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.retired
}

// CommitCount returns the number of sequence numbers newly recorded.
func (w *Window) CommitCount() uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.commits
}

// Check performs the read-only freshness test against the committed state.
// It never mutates the window and is safe for concurrent use.
func (w *Window) Check(seq uint64) Verdict {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.checkLocked(seq)
}

func (w *Window) checkLocked(seq uint64) Verdict {
	if w.retired {
		return VerdictRotation
	}
	if seq == 0 {
		return VerdictReplay
	}
	if seq >= w.threshold {
		// The crossing packet itself is accepted through Commit, which both
		// records it and retires the generation. A pre-auth Check signals the
		// caller that rotation is imminent but the packet is still eligible.
		return VerdictAccept
	}
	if w.last == 0 || seq > w.last {
		return VerdictAccept
	}
	// seq <= last: it must lie inside [last-width+1, last].
	if w.last-seq >= w.width {
		return VerdictReplay
	}
	if w.bitmap[w.wordIndexLocked(seq)]&(uint64(1)<<(seq&(wordBits-1))) != 0 {
		return VerdictReplay
	}
	return VerdictAccept
}

// Commit records an authenticated sequence number. It is the only mutation
// entry point and re-validates freshness under the lock, so concurrent
// two-phase flows are linearized: exactly one caller records a given seq.
//
// Committing a seq at/above the rotation threshold advances the ring
// normally, records the packet, and retires the generation, returning
// OutcomeRotation. Subsequent Commit/Check calls return OutcomeRetired /
// VerdictRotation until Reset.
func (w *Window) Commit(seq uint64) Outcome {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.commitLocked(seq)
}

func (w *Window) commitLocked(seq uint64) Outcome {
	if w.retired {
		return OutcomeRetired
	}
	if seq == 0 {
		return OutcomeInvalid
	}

	crossesThreshold := seq >= w.threshold

	if w.last == 0 || seq > w.last {
		w.advanceAndClearLocked(seq)
		w.commits++
		if crossesThreshold {
			w.retired = true
			return OutcomeRotation
		}
		return OutcomeCommitted
	}

	// seq <= last: old/ordered packet.
	if w.last-seq >= w.width {
		return OutcomeStale
	}
	word := w.wordIndexLocked(seq)
	bit := uint64(1) << (seq & (wordBits - 1))
	if w.bitmap[word]&bit != 0 {
		return OutcomeDuplicate
	}
	w.bitmap[word] |= bit
	w.commits++
	if crossesThreshold {
		// Defensive: an ordered seq cannot normally reach the ceiling while
		// last is below it, but keep the policy uniform.
		w.retired = true
		return OutcomeRotation
	}
	return OutcomeCommitted
}

// advanceAndClearLocked is the full transition used by Commit. It clears the
// stale cyclic interval before setting the new head bit.
func (w *Window) advanceAndClearLocked(seq uint64) {
	if w.last == 0 {
		// First authenticated packet: the ring starts zeroed; just record it.
		w.last = seq
		w.bitmap[w.wordIndexLocked(seq)] |= uint64(1) << (seq & (wordBits - 1))
		return
	}

	distance := seq - w.last
	if distance >= w.width {
		// The jump crosses the entire window width: every old bit is stale.
		for i := range w.bitmap {
			w.bitmap[i] = 0
		}
	} else {
		startFlat := (w.last + 1) & (w.width - 1)
		w.clearCyclicRangeLocked(startFlat, distance)
	}

	w.last = seq
	w.bitmap[w.wordIndexLocked(seq)] |= uint64(1) << (seq & (wordBits - 1))
}

// clearCyclicRangeLocked clears count consecutive ring bits starting at flat
// bit position start, wrapping at the window boundary. count < w.width.
func (w *Window) clearCyclicRangeLocked(start, count uint64) {
	if count == 0 {
		return
	}
	end := start + count
	if end <= w.width {
		w.clearLinearRangeLocked(start, count)
		return
	}
	w.clearLinearRangeLocked(start, w.width-start)
	w.clearLinearRangeLocked(0, end-w.width)
}

// clearLinearRangeLocked clears count bits [start, start+count) inside one
// non-wrapping segment of the flat bitmap.
func (w *Window) clearLinearRangeLocked(start, count uint64) {
	firstWord := start >> wordShift
	firstBit := start & (wordBits - 1)
	lastPos := start + count - 1
	lastWord := lastPos >> wordShift
	lastBit := lastPos & (wordBits - 1)

	if firstWord == lastWord {
		mask := (^uint64(0) << firstBit) & (^uint64(0) >> (wordBits - 1 - lastBit))
		w.bitmap[firstWord] &^= mask
		return
	}
	// Clear the tail of the first word (firstBit..63).
	w.bitmap[firstWord] &^= ^uint64(0) << firstBit
	// Whole intermediate words.
	for word := firstWord + 1; word < lastWord; word++ {
		w.bitmap[word] = 0
	}
	// Clear the head of the last word (0..lastBit).
	if lastBit == wordBits-1 {
		w.bitmap[lastWord] = 0
	} else {
		w.bitmap[lastWord] &^= (uint64(1) << (lastBit + 1)) - 1
	}
}

func (w *Window) wordIndexLocked(seq uint64) uint64 {
	return (seq >> wordShift) & w.wordMask
}

// Verify runs the intended two-phase protocol in one call:
//
//  1. Check the sequence against committed state (no mutation).
//  2. Invoke authenticate (typically AEAD Open) with the sequence number.
//  3. Only on nil error, Commit the window transition.
//
// If authentication fails, the bitmap and high-water mark are untouched and
// the returned error wraps the authenticator error. Early replay/retirement
// verdicts skip the callback entirely.
func (w *Window) Verify(seq uint64, authenticate Authenticator) VerifyResult {
	switch w.Check(seq) {
	case VerdictReplay:
		return VerifyResult{Outcome: OutcomeDuplicate, Err: fmt.Errorf("%w: seq=%d", ErrReplay, seq)}
	case VerdictRotation:
		return VerifyResult{Outcome: OutcomeRetired, Err: ErrRetired}
	}

	if authenticate == nil {
		return VerifyResult{Outcome: OutcomeAuthFailed, Err: errors.New("replay: nil authenticator")}
	}
	if err := authenticate(seq); err != nil {
		return VerifyResult{
			Outcome: OutcomeAuthFailed,
			Err:     fmt.Errorf("replay: authentication failed for seq=%d: %w", seq, err),
		}
	}

	outcome := w.Commit(seq)
	res := VerifyResult{Outcome: outcome}
	switch outcome {
	case OutcomeDuplicate:
		res.Err = fmt.Errorf("%w: seq=%d", ErrReplay, seq)
	case OutcomeStale:
		res.Err = fmt.Errorf("%w: seq=%d (stale)", ErrReplay, seq)
	case OutcomeRotation:
		res.Err = fmt.Errorf("%w: seq=%d", ErrRotationRequired, seq)
	case OutcomeRetired:
		res.Err = ErrRetired
	case OutcomeInvalid:
		res.Err = fmt.Errorf("replay: invalid sequence %d", seq)
	}
	return res
}

// VerifyResult is the result of a Verify call.
type VerifyResult struct {
	// Outcome is the final window outcome.
	Outcome Outcome
	// Err is non-nil for every non-Committed outcome (and wraps the AEAD
	// error for OutcomeAuthFailed).
	Err error
}

// Committed reports whether the sequence was accepted and recorded.
func (r VerifyResult) Committed() bool { return r.Outcome == OutcomeCommitted }

// Contains reports whether seq is currently recorded in the committed bitmap
// (within the window). It is a locked read used by tests and integrations.
func (w *Window) Contains(seq uint64) bool {
	w.mu.Lock()
	defer w.mu.Unlock()
	if w.last == 0 || seq == 0 {
		return false
	}
	if seq > w.last || w.last-seq >= w.width {
		return false
	}
	return w.bitmap[w.wordIndexLocked(seq)]&(uint64(1)<<(seq&(wordBits-1))) != 0
}

// BitmapSnapshot returns a copy of the ring words for white-box tests and
// diagnostics.
func (w *Window) BitmapSnapshot() []uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	out := make([]uint64, len(w.bitmap))
	copy(out, w.bitmap)
	return out
}

// Reset clears all replay state and the retired flag. It is called when a new
// session key generation is installed; the old generation's key material is
// zeroed by the session key ring, not here.
func (w *Window) Reset() {
	w.mu.Lock()
	defer w.mu.Unlock()
	for i := range w.bitmap {
		w.bitmap[i] = 0
	}
	w.last = 0
	w.retired = false
	w.commits = 0
}
