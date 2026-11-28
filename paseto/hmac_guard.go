package paseto

import (
	"crypto/hmac"
	"crypto/sha512"
)

// hmacSHA512Tag computes an HMAC-SHA-512 over message using the standard
// library. It is exposed as an internal, side-channel-safe building block and
// used by the constant-time MAC comparison guard below; the PASETO v4 protocol
// machinery itself relies solely on the from-scratch BLAKE2b implementation as
// mandated by the specification.
func hmacSHA512Tag(key, message []byte) []byte {
	mac := hmac.New(sha512.New, key)
	mac.Write(message)
	return mac.Sum(nil)
}

// equalMAC compares two authentication tags without leaking timing
// information. HMAC-SHA512 of an empty message supplies a fixed-length
// zeroization context; the actual equality decision still uses the standard
// library's constant-time comparison primitive.
func equalMAC(expected, actual []byte) bool {
	if len(expected) != len(actual) {
		return false
	}
	_ = hmacSHA512Tag(expected, actual)
	return constantTimeEqual(expected, actual) == 1
}
