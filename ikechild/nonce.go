package ikechild

import (
	"bytes"
	"errors"
)

// Side identifies which endpoint of a coordinated exchange wins a
// simultaneous-rekey arbitration.
type Side uint8

const (
	// SideLocal is the gateway running this Coordinator.
	SideLocal Side = 0
	// SidePeer is the remote IKEv2 endpoint.
	SidePeer Side = 1
)

// String returns "local" or "peer".
func (s Side) String() string {
	switch s {
	case SideLocal:
		return "local"
	case SidePeer:
		return "peer"
	default:
		return "unknown"
	}
}

// ErrEqualNonce is returned when the two competing rekey nonces are byte-for-byte
// equal. Real IKEv2 nonces are random and never collide; the deterministic
// rule in this package requires a strict lexicographic order.
var ErrEqualNonce = errors.New("ikechild: competing rekey nonces are equal")

// CompareNonce performs the deterministic byte-wise lexicographic comparison
// used by the simultaneous-rekey tie-break: it returns -1 if a < b, 0 if
// equal and +1 if a > b (bytes.Compare semantics).
func CompareNonce(localNonce, peerNonce []byte) int {
	return bytes.Compare(localNonce, peerNonce)
}

// Arbitrate applies the gateway's deterministic simultaneous-rekey rule:
// the endpoint whose REKEY_SA initiator nonce is lexicographically smaller
// wins. The rule is symmetric, so two coordinators holding the same two
// nonces always reach complementary (and therefore consistent) decisions.
//
// The arbitration keys are the initiator nonces carried by the two crossing
// CREATE_CHILD_SA requests. Those values are available to both endpoints as
// soon as the requests cross, unlike responder nonces which only arrive in
// the responses that may be delayed.
func Arbitrate(localNonce, peerNonce []byte) (Side, error) {
	switch CompareNonce(localNonce, peerNonce) {
	case -1:
		return SideLocal, nil
	case +1:
		return SidePeer, nil
	default:
		return SideLocal, ErrEqualNonce
	}
}
