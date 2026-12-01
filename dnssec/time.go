package dnssec

import (
	"fmt"
	"time"
)

// SerialLess implements RFC 1982 serial number comparison.
// It reports whether a is before b in the 32-bit serial circle. Comparisons
// whose forward distance is exactly 2^31 are ambiguous and return false.
func SerialLess(a, b uint32) bool {
	return int32(b-a) > 0
}

// SerialLE reports whether a is equal to or before b under RFC 1982 arithmetic.
func SerialLE(a, b uint32) bool {
	return a == b || SerialLess(a, b)
}

// RRSIGTimeValid checks whether now lies in [Inception, Expiration] using
// RFC 1982 wrapped serial arithmetic.
func RRSIGTimeValid(inception, expiration, now uint32) bool {
	return SerialLE(inception, now) && SerialLE(now, expiration)
}

// CheckRRSIGTime validates an RRSIG validity interval against the supplied time.
func CheckRRSIGTime(sig *RRSIG, now time.Time) error {
	if sig == nil {
		return fmt.Errorf("%w: nil RRSIG", ErrInvalidTime)
	}
	current := uint32(now.Unix())
	if !RRSIGTimeValid(sig.Inception, sig.Expiration, current) {
		return fmt.Errorf("%w: now serial %d not in [%d, %d]", ErrInvalidTime, current, sig.Inception, sig.Expiration)
	}
	return nil
}
