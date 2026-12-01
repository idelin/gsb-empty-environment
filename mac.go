package wgverify

import (
	"crypto/subtle"
)

// WireGuard MAC domain-separation labels (the trailing dashes are part of the
// protocol label and are hashed verbatim).
const (
	MAC1Label = "mac1----"
	MAC2Label = "mac2----"

	// CookieLabel binds the derived source-IP cookie to this verification profile.
	CookieLabel = "wg-cookie-v1\x00"
)

// MAC1Key derives the WireGuard MAC1 key:
//
//	mac1_key = BLAKE2s-256("mac1----" || peer_static_pub)
//
// peerStaticPub is the 32-byte static public key of the key expected by the
// verifier (for an inbound WireGuard handshake this is the gateway's own
// static public key, which anonymous scanners do not know).
func MAC1Key(peerStaticPub []byte) [Blake2s256Size]byte {
	return BLAKE2s256([]byte(MAC1Label), peerStaticPub)
}

// ComputeMAC1 computes the 16-byte MAC1 for a Type 1/2 frame. The MAC is
// BLAKE2s-128 keyed with MAC1Key(peerStaticPub) over every frame byte
// preceding the MAC1 field (MAC1 sits immediately before MAC2, i.e. at
// len(frame)-32).
func ComputeMAC1(frame []byte, peerStaticPub []byte) [MACSize]byte {
	key := MAC1Key(peerStaticPub)
	prefix := frame[:len(frame)-2*MACSize]
	mac, err := BLAKE2s128Keyed(key[:], prefix)
	if err != nil {
		// key is always 32 bytes and prefix is arbitrary; this cannot fail.
		panic(err)
	}
	return mac
}

// VerifyMAC1 recomputes MAC1 and compares it with the frame's 16-byte MAC1
// field in constant time. It returns false for unsupported lengths or any
// mismatch; callers must treat false as a silent drop.
func VerifyMAC1(frame []byte, peerStaticPub []byte) bool {
	var offset int
	switch len(frame) {
	case InitiationSize:
		offset = InitiationMAC1Offset
	case ResponseSize:
		offset = ResponseMAC1Offset
	default:
		return false
	}
	if len(peerStaticPub) != 32 {
		return false
	}
	expected := ComputeMAC1(frame, peerStaticPub)
	var actual [MACSize]byte
	copy(actual[:], frame[offset:offset+MACSize])
	return subtle.ConstantTimeCompare(expected[:], actual[:]) == 1
}

// MAC2Key derives the MAC2 key from a source-IP cookie token:
//
//	mac2_key = BLAKE2s-256("mac2----" || cookie)
func MAC2Key(cookie []byte) [Blake2s256Size]byte {
	return BLAKE2s256([]byte(MAC2Label), cookie)
}

// ComputeMAC2 computes the 16-byte MAC2 for a Type 1/2 frame. MAC2 is
// BLAKE2s-128 keyed with MAC2Key(cookie) over every byte preceding the
// MAC2 field, which includes the already-computed MAC1 field.
func ComputeMAC2(frame []byte, cookie []byte) [MACSize]byte {
	key := MAC2Key(cookie)
	prefix := frame[:len(frame)-MACSize]
	mac, err := BLAKE2s128Keyed(key[:], prefix)
	if err != nil {
		panic(err)
	}
	return mac
}

// VerifyMAC2 recomputes MAC2 for the cookie and compares it with the
// frame's trailing 16-byte MAC2 field in constant time.
func VerifyMAC2(frame []byte, cookie []byte) bool {
	if len(frame) != InitiationSize && len(frame) != ResponseSize {
		return false
	}
	expected := ComputeMAC2(frame, cookie)
	var actual [MACSize]byte
	copy(actual[:], frame[len(frame)-MACSize:])
	return subtle.ConstantTimeCompare(expected[:], actual[:]) == 1
}

// ConstantTimeEqual compares two MAC-sized byte slices in constant time.
func ConstantTimeEqual(a, b []byte) bool {
	return subtle.ConstantTimeCompare(a, b) == 1
}
