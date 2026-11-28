package rack

// Sequence numbers are compared using 32-bit serial-number arithmetic
// (RFC 1982).  A packet range [start, end) may cross the 2^32 boundary; all
// helpers below operate modulo 2^32 and assume that an individual range is
// shorter than 2^31 bytes.

// SeqLess reports whether a precedes b in serial-number order.
func SeqLess(a, b uint32) bool {
	return int32(a-b) < 0
}

// SeqLessEq reports whether a precedes or equals b in serial-number order.
func SeqLessEq(a, b uint32) bool {
	return a == b || SeqLess(a, b)
}

// SeqGreater reports whether a follows b in serial-number order.
func SeqGreater(a, b uint32) bool {
	return SeqLess(b, a)
}

// SeqGreaterEq reports whether a follows or equals b in serial-number order.
func SeqGreaterEq(a, b uint32) bool {
	return a == b || SeqGreater(a, b)
}

// SeqInRange reports whether x lies in the half-open interval [start, end).
// The interval and x are interpreted with serial-number arithmetic, so the
// interval may wrap past 2^32.
func SeqInRange(x, start, end uint32) bool {
	return uint32(x-start) < uint32(end-start)
}

// SeqLen returns the length of [start, end) in serial-number arithmetic.
func SeqLen(start, end uint32) uint32 {
	return end - start
}

// rangesOverlap reports whether [aStart, aEnd) and [bStart, bEnd) overlap.
func rangesOverlap(aStart, aEnd, bStart, bEnd uint32) bool {
	return SeqLess(aStart, bEnd) && SeqLess(bStart, aEnd)
}

// rangeContains reports whether [outerStart, outerEnd) contains
// [innerStart, innerEnd).
func rangeContains(outerStart, outerEnd, innerStart, innerEnd uint32) bool {
	return SeqLessEq(outerStart, innerStart) && SeqLessEq(innerEnd, outerEnd)
}
