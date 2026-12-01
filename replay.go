package wgverify

import (
	"encoding/binary"
	"fmt"
	"sync"
	"time"
)

const (
	// ReplayWindowBits is the RFC 6479-style anti-replay window width in bits.
	ReplayWindowBits = 2048
	// ReplayWindowBytes is the bitmap size (2048 bits = 256 bytes).
	ReplayWindowBytes = ReplayWindowBits / 8

	// RejectAfterMessages is the WireGuard hard counter cutoff:
	// 2^64 - 2^13 - 1 = 0xFFFFFFFFFFFFDFFF. A counter greater than or equal
	// to this value must never be accepted.
	RejectAfterMessages uint64 = 0xFFFFFFFFFFFFDFFF

	// RejectAfterTime is the maximum lifetime of a transport session.
	RejectAfterTime = 180 * time.Second

	// TAI64Base is the TAI64 label bias (2^62) added to Unix seconds when
	// encoding timestamps in the TAI64N wire format.
	TAI64Base uint64 = 1 << 62
)

// Replay and session errors.
var (
	// ErrTimestampReplay means a handshake TAI64N timestamp is equal to or
	// older than the last accepted timestamp for the same peer.
	ErrTimestampReplay = fmt.Errorf("wgverify: TAI64N timestamp is not strictly increasing for peer")
	// ErrCounterReplay means a transport counter is duplicated or falls
	// outside the sliding window lower bound.
	ErrCounterReplay = fmt.Errorf("wgverify: transport counter replay or outside sliding window")
	// ErrCounterLimit means the counter reached RejectAfterMessages.
	ErrCounterLimit = fmt.Errorf("wgverify: transport counter reached RejectAfterMessages")
	// ErrSessionExpired means the transport session is older than RejectAfterTime.
	ErrSessionExpired = fmt.Errorf("wgverify: transport session exceeded RejectAfterTime")
)

// TAI64N is a 12-byte big-endian TAI64N timestamp: 8 seconds followed by
// 4 nanoseconds.
type TAI64N struct {
	Seconds     uint64
	Nanoseconds uint32
}

// DecodeTAI64N decodes exactly 12 big-endian bytes.
func DecodeTAI64N(b []byte) (TAI64N, error) {
	if len(b) != TAI64NSize {
		return TAI64N{}, fmt.Errorf("%w: got %d bytes", ErrTAI64NLength, len(b))
	}
	return TAI64N{
		Seconds:     binary.BigEndian.Uint64(b[:8]),
		Nanoseconds: binary.BigEndian.Uint32(b[8:12]),
	}, nil
}

// EncodeTAI64N encodes the timestamp into 12 big-endian bytes.
func EncodeTAI64N(ts TAI64N) [TAI64NSize]byte {
	var b [TAI64NSize]byte
	binary.BigEndian.PutUint64(b[:8], ts.Seconds)
	binary.BigEndian.PutUint32(b[8:12], ts.Nanoseconds)
	return b
}

// TAI64NFromTime converts a wall-clock time to the TAI64N label space used
// on the WireGuard wire (Unix seconds plus the 2^62 TAI64 bias).
func TAI64NFromTime(t time.Time) TAI64N {
	return TAI64N{
		Seconds:     uint64(t.Unix()) + TAI64Base,
		Nanoseconds: uint32(t.Nanosecond()),
	}
}

// Compare returns -1 if t is before other, 0 if equal, 1 if after.
func (t TAI64N) Compare(other TAI64N) int {
	if t.Seconds != other.Seconds {
		if t.Seconds < other.Seconds {
			return -1
		}
		return 1
	}
	if t.Nanoseconds != other.Nanoseconds {
		if t.Nanoseconds < other.Nanoseconds {
			return -1
		}
		return 1
	}
	return 0
}

// After reports whether t is strictly greater than other.
func (t TAI64N) After(other TAI64N) bool { return t.Compare(other) > 0 }

// String renders the timestamp as seconds.nanoseconds.
func (t TAI64N) String() string {
	return fmt.Sprintf("%d.%09d", t.Seconds, t.Nanoseconds)
}

// TimestampTracker enforces strictly monotonic TAI64N timestamps per peer.
// It is safe for concurrent use.
type TimestampTracker struct {
	mu   sync.Mutex
	last map[string]TAI64N
}

// NewTimestampTracker creates an empty handshake timestamp tracker.
func NewTimestampTracker() *TimestampTracker {
	return &TimestampTracker{last: make(map[string]TAI64N)}
}

// Check validates ts against the last accepted timestamp for peerID. A
// timestamp equal to or older than the previous one is rejected; only an
// accepted timestamp advances the state.
func (t *TimestampTracker) Check(peerID string, ts TAI64N) error {
	t.mu.Lock()
	defer t.mu.Unlock()
	if previous, ok := t.last[peerID]; ok && !ts.After(previous) {
		return fmt.Errorf("%w: peer=%q new=%s last=%s", ErrTimestampReplay, peerID, ts, previous)
	}
	t.last[peerID] = ts
	return nil
}

// Last returns the last accepted timestamp for a peer.
func (t *TimestampTracker) Last(peerID string) (TAI64N, bool) {
	t.mu.Lock()
	defer t.mu.Unlock()
	ts, ok := t.last[peerID]
	return ts, ok
}

// Reset drops the tracked timestamp for a peer (e.g. after a rekey).
func (t *TimestampTracker) Reset(peerID string) {
	t.mu.Lock()
	defer t.mu.Unlock()
	delete(t.last, peerID)
}

// CounterWindow is an RFC 6479-style fixed 2048-bit sliding replay window for
// 64-bit transport counters. Bit d of the bitmap tracks counter
// last-d (bit 0 is the newest accepted counter). It is safe for concurrent
// use.
type CounterWindow struct {
	mu     sync.Mutex
	last   uint64
	bitmap [ReplayWindowBytes]byte
}

// NewCounterWindow creates a window with last=0 and an empty bitmap.
func NewCounterWindow() *CounterWindow {
	return &CounterWindow{}
}

// Check accepts a fresh counter and advances the window, or returns
// ErrCounterReplay for a duplicate or a counter at least 2048 behind the
// newest counter.
func (w *CounterWindow) Check(counter uint64) error {
	w.mu.Lock()
	defer w.mu.Unlock()

	if counter > w.last {
		shift := counter - w.last
		if shift >= ReplayWindowBits {
			// Jump beyond the window: the whole bitmap is stale.
			w.bitmap = [ReplayWindowBytes]byte{}
		} else {
			shiftBitmapLeft(&w.bitmap, shift)
		}
		w.last = counter
		w.bitmap[0] |= 0x01 // mark the newest counter at distance 0
		return nil
	}

	distance := w.last - counter
	if distance >= ReplayWindowBits {
		return fmt.Errorf("%w: counter %d is %d behind newest %d",
			ErrCounterReplay, counter, distance, w.last)
	}
	index := distance / 8
	mask := byte(1) << (distance % 8)
	if w.bitmap[index]&mask != 0 {
		return fmt.Errorf("%w: counter %d already accepted", ErrCounterReplay, counter)
	}
	w.bitmap[index] |= mask
	return nil
}

// Last returns the newest accepted counter.
func (w *CounterWindow) Last() uint64 {
	w.mu.Lock()
	defer w.mu.Unlock()
	return w.last
}

// shiftBitmapLeft shifts the little-endian bit array b left by shift bits
// (toward higher counter distances), discarding bits that leave the
// 2048-bit window. Caller holds the window lock.
func shiftBitmapLeft(b *[ReplayWindowBytes]byte, shift uint64) {
	byteShift := int(shift / 8)
	bitShift := uint(shift % 8)
	var shifted [ReplayWindowBytes]byte
	for i := 0; i < ReplayWindowBytes; i++ {
		var value byte
		if src := i - byteShift; src >= 0 && src < ReplayWindowBytes {
			value |= b[src] << bitShift
		}
		if bitShift != 0 {
			if src := i - byteShift - 1; src >= 0 && src < ReplayWindowBytes {
				value |= b[src] >> (8 - bitShift)
			}
		}
		shifted[i] = value
	}
	*b = shifted
}

// TransportSession binds a counter window to a session start time and
// enforces the WireGuard RejectAfterMessages / RejectAfterTime hard limits.
type TransportSession struct {
	startedAt time.Time
	window    *CounterWindow
}

// NewTransportSession starts a session at startedAt with a fresh window.
func NewTransportSession(startedAt time.Time) *TransportSession {
	return &TransportSession{startedAt: startedAt, window: NewCounterWindow()}
}

// StartedAt returns the session start time.
func (s *TransportSession) StartedAt() time.Time { return s.startedAt }

// Window exposes the underlying sliding window (primarily for inspection).
func (s *TransportSession) Window() *CounterWindow { return s.window }

// Age returns the session age at now.
func (s *TransportSession) Age(now time.Time) time.Duration { return now.Sub(s.startedAt) }

// Check enforces the time and message limits followed by the replay window.
func (s *TransportSession) Check(counter uint64, now time.Time) error {
	if age := now.Sub(s.startedAt); age >= RejectAfterTime {
		return fmt.Errorf("%w: age=%s (limit %s)", ErrSessionExpired, age, RejectAfterTime)
	}
	if counter >= RejectAfterMessages {
		return fmt.Errorf("%w: counter=%d limit=%d", ErrCounterLimit, counter, RejectAfterMessages)
	}
	return s.window.Check(counter)
}

// CheckTransportFrame parses a Type 4 frame and validates its counter against
// the session. It returns the parsed transport view on success.
func CheckTransportFrame(raw []byte, session *TransportSession, now time.Time) (*Transport, error) {
	pkt, err := ParseFrame(raw)
	if err != nil {
		return nil, err
	}
	if pkt.Type != FrameTypeTransport {
		return nil, fmt.Errorf("%w: expected Type 4 Transport Data, got Type %d", ErrUnknownFrameType, pkt.Type)
	}
	if err := session.Check(pkt.Transport.Counter(), now); err != nil {
		return nil, err
	}
	return pkt.Transport, nil
}
