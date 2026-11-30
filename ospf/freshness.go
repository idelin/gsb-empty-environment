package ospf

// Freshness is the result of comparing two instances of the same LSA
// (same LS type, Link State ID and Advertising Router).
type Freshness int

const (
	// FreshnessSame means the two instances are functionally identical.
	FreshnessSame Freshness = iota
	// FreshnessNewer means candidate is more recent than current.
	FreshnessNewer
	// FreshnessOlder means candidate is an older instance than current.
	FreshnessOlder
)

// CompareLSA implements the RFC 2328 §13.1 LSA comparison steps.
//
// The instances are assumed to share the same LSA key. Sequence numbers are
// compared in their linear signed range (MinLSSequence 0x80000001 through
// MaxLSSequence 0x7FFFFFFF), then the Fletcher checksum, then LS age using
// the MaxAge / MaxAgeDiff rules. The result describes candidate relative to
// current: FreshnessNewer, FreshnessSame or FreshnessOlder.
func CompareLSA(candidate, current *LSA) Freshness {
	c := candidate.Header
	x := current.Header

	// Step 1: larger sequence number wins. The sequence space is a signed
	// linear range, so interpret both values as signed 32-bit integers.
	cs := int32(c.Sequence)
	xs := int32(x.Sequence)
	if cs > xs {
		return FreshnessNewer
	}
	if cs < xs {
		return FreshnessOlder
	}

	// Step 2: on equal sequence numbers, the larger checksum wins.
	if c.Checksum > x.Checksum {
		return FreshnessNewer
	}
	if c.Checksum < x.Checksum {
		return FreshnessOlder
	}

	// Step 3: equal checksum. An instance already at MaxAge is preferred,
	// because it flushes the LSA from the domain.
	if c.Age == MaxAge && x.Age != MaxAge {
		return FreshnessNewer
	}
	if x.Age == MaxAge && c.Age != MaxAge {
		return FreshnessOlder
	}

	// Step 4: when the age difference exceeds MaxAgeDiff the younger
	// (smaller age) instance wins; otherwise the instances are treated as
	// the same LSA and the existing one is retained.
	diff := ageDiff(c.Age, x.Age)
	if diff > MaxAgeDiff {
		if c.Age < x.Age {
			return FreshnessNewer
		}
		return FreshnessOlder
	}
	return FreshnessSame
}

func ageDiff(a, b uint16) uint16 {
	if a > b {
		return a - b
	}
	return b - a
}

// FletcherChecksum computes the RFC 2328 §12.1.7 Fletcher checksum over a
// byte stream whose two-byte checksum field (at checksumOffset and
// checksumOffset+1) is temporarily treated as zero. The returned value is
// stored big-endian into that field; FletcherResidual then verifies to zero.
func FletcherChecksum(data []byte, checksumOffset int) uint16 {
	savedHi := data[checksumOffset]
	savedLo := data[checksumOffset+1]
	data[checksumOffset] = 0
	data[checksumOffset+1] = 0

	c0 := 0
	c1 := 0
	for _, b := range data {
		c0 += int(b)
		c1 += c0
	}

	data[checksumOffset] = savedHi
	data[checksumOffset+1] = savedLo

	length := len(data)
	mod255 := func(v int) int {
		v %= 255
		if v < 0 {
			v += 255
		}
		return v
	}

	// Solve for the checksum bytes X (offset p) and Y (offset p+1) such that
	// the completed stream has both accumulators ≡ 0 (mod 255):
	//   X + Y            ≡ -C0
	//   wX*X + wY*Y      ≡ -C1,  weights wX = L-p, wY = L-(p+1)
	p := checksumOffset
	wX := length - p
	wY := length - (p + 1)
	sum := mod255(-c0)
	weighted := mod255(-c1)
	x := mod255((weighted - wY*sum) / (wX - wY))
	y := mod255(sum - x)

	return uint16(x)<<8 | uint16(y)
}

// FletcherResidual runs the raw Fletcher accumulators over data without
// blanking any field. A byte stream whose checksum field has been filled with
// FletcherChecksum yields a zero residual (both accumulators ≡ 0 mod 255),
// the standard verification technique (RFC 2328 §12.1.7).
func FletcherResidual(data []byte) uint16 {
	c0 := 0
	c1 := 0
	for _, b := range data {
		c0 += int(b)
		c1 += c0
	}
	return uint16((c0%255)<<8 | (c1 % 255))
}
