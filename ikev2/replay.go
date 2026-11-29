package ikev2

import "sync"

// ReplayWindow is a fixed-size sliding-window anti-replay bitmap for 32-bit
// IKEv2 message IDs (RFC 7296 2.3). Internally IDs are extended to uint64 so
// 2^32 wrap-around is handled correctly. Bit 0 of bitmap represents the
// highest accepted ID, bit i represents highest-i. All methods are safe for
// concurrent use.
type ReplayWindow struct {
	mu      sync.Mutex
	size    uint64
	highest uint64 // newest accepted (extended) message ID
	bitmap  uint64
	started bool
}

// NewReplayWindow creates a window covering the given number of most recent
// message IDs (clamped to 1..64, defaulting to 64 for out-of-range values).
func NewReplayWindow(size int) *ReplayWindow {
	if size < 1 || size > 64 {
		size = 64
	}
	return &ReplayWindow{size: uint64(size)}
}

func extendID(base uint64, id uint32) uint64 {
	lo := base &^ 0xffffffff
	v := lo | uint64(id)
	// Pick the representation closest to base so wrap-around works.
	if delta := int64(v - base); delta > int64(1<<31) {
		v -= 1 << 32
	} else if delta < -int64(1<<31) {
		v += 1 << 32
	}
	return v
}

// CheckAndRecord accepts a fresh message ID and marks it seen, or rejects an
// ID that was already processed or that falls behind the sliding window.
func (w *ReplayWindow) CheckAndRecord(id uint32) error {
	w.mu.Lock()
	defer w.mu.Unlock()
	if !w.started {
		w.started = true
		w.highest = uint64(id)
		w.bitmap = 1
		return nil
	}
	v := extendID(w.highest, id)
	if v > w.highest {
		shift := v - w.highest
		if shift >= 64 {
			w.bitmap = 0
		} else {
			w.bitmap <<= shift
		}
		w.bitmap |= 1
		w.highest = v
		return nil
	}
	age := w.highest - v // bit for v sits at index age
	if age >= w.size {
		return ErrReplay
	}
	mask := uint64(1) << age
	if w.bitmap&mask != 0 {
		return ErrReplay
	}
	w.bitmap |= mask
	return nil
}

// Peer identifies which endpoint's message ID space a window tracks.
type Peer int

const (
	// PeerInitiator tracks IDs in messages sent by the IKE initiator.
	PeerInitiator Peer = iota
	// PeerResponder tracks IDs in messages sent by the IKE responder.
	PeerResponder
)

// ReplayPair holds the two independent sliding windows mandated by RFC 7296
// 2.3: one for each direction's message ID counter.
type ReplayPair struct {
	initiator *ReplayWindow
	responder *ReplayWindow
}

// NewReplayPair creates the initiator/responder window pair.
func NewReplayPair(size int) *ReplayPair {
	return &ReplayPair{
		initiator: NewReplayWindow(size),
		responder: NewReplayWindow(size),
	}
}

// CheckAndRecord validates an ID in the selected peer's window.
func (r *ReplayPair) CheckAndRecord(peer Peer, id uint32) error {
	if peer == PeerInitiator {
		return r.initiator.CheckAndRecord(id)
	}
	return r.responder.CheckAndRecord(id)
}
