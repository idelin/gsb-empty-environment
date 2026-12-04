package dnsupdate

// serialMod is the modulus of the 32-bit serial number space (RFC 1982).
const serialMod uint64 = 1 << 32

// SerialLess reports whether s1 < s2 using RFC 1982 section 3.2 serial
// number arithmetic. Equal serials are not less.
func SerialLess(s1, s2 uint32) bool {
	if s1 == s2 {
		return false
	}
	d := (uint64(s2) - uint64(s1)) % serialMod
	return d > 0 && d < serialMod/2
}

// SerialGreater reports whether s1 > s2 using RFC 1982 ordering.
func SerialGreater(s1, s2 uint32) bool {
	return SerialLess(s2, s1)
}

// IncrementSerial adds one to a 32-bit serial with wraparound, per
// RFC 1982 section 3.3 (addition within the range 0..2^31-2).
func IncrementSerial(serial uint32) uint32 {
	return serial + 1
}
