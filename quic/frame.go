package quic

import (
	"errors"
)

// Space identifies one of the three RFC 9000 packet number spaces.
type Space int

const (
	SpaceInitial Space = iota
	SpaceHandshake
	SpaceAppData
)

// String returns the RFC name of the space.
func (s Space) String() string {
	switch s {
	case SpaceInitial:
		return "Initial"
	case SpaceHandshake:
		return "Handshake"
	case SpaceAppData:
		return "ApplicationData"
	default:
		return "Invalid"
	}
}

// AckRange describes one contiguous span of acknowledged packet numbers:
// every packet number in [Smallest, Largest] has been acknowledged.
type AckRange struct {
	Smallest uint64
	Largest  uint64
}

// ECNCounts mirrors the per-ECN-codepoint counters carried in an ACK frame
// (RFC 9000, Section 19.3). Zero values mean the frame carried no ECN block.
type ECNCounts struct {
	ECT0    uint64
	ECT1    uint64
	ECNCE   uint64
	Present bool
}

// AckFrame is a decoded QUIC ACK frame. Ranges are stored in the order they
// appear on the wire, which is descending by packet number: the first range
// contains LargestAcked.
type AckFrame struct {
	// LargestAcked is the largest packet number acknowledged in this frame.
	LargestAcked uint64
	// AckDelay is the ack_delay field, already scaled into microseconds by
	// the decoder using the connection's ack_delay_exponent.
	AckDelayMicrosec uint64
	// Ranges contains all acknowledged ranges, ordered by decreasing packet
	// number. Every range satisfies Smallest <= Largest.
	Ranges []AckRange
	// ECN holds the ECN counters when the frame includes an ECN block.
	ECN ECNCounts
}

// Frame type bytes for the four ACK frame variants (RFC 9000 Section 19.3).
const (
	frameACK     = 0x02
	frameACKECN  = 0x03
	maxVarInt    = (1 << 62) - 1
	maxAckRanges = 1 << 30
	defaultExp   = 3
	maxAckExp    = 20
)

var (
	errTruncated      = errors.New("quic: truncated ACK frame")
	errBadAckRange    = errors.New("quic: malformed ACK range")
	errBadAckDelayExp = errors.New("quic: invalid ack_delay_exponent")
	errBadVarInt      = errors.New("quic: malformed variable-length integer")
	errEmptyAck       = errors.New("quic: ACK frame must contain at least one range")
)

// DecodeAckFrame parses an ACK frame. b begins at the frame-type byte.
// ackDelayExponent is the connection's negotiated ack_delay_exponent (3 for
// QUIC v1 unless transport parameters override it).
func DecodeAckFrame(b []byte, ackDelayExponent uint8) (*AckFrame, error) {
	if ackDelayExponent > maxAckExp {
		return nil, errBadAckDelayExp
	}
	br := &byteReader{buf: b}
	typ, err := br.varInt()
	if err != nil {
		return nil, err
	}
	if typ != frameACK && typ != frameACKECN {
		return nil, errors.New("quic: not an ACK frame")
	}
	f := &AckFrame{}
	if f.LargestAcked, err = br.varInt(); err != nil {
		return nil, err
	}
	rawDelay, err := br.varInt()
	if err != nil {
		return nil, err
	}
	f.AckDelayMicrosec = rawDelay << ackDelayExponent
	rangeCount, err := br.varInt()
	if err != nil {
		return nil, err
	}
	if rangeCount > maxAckRanges {
		return nil, errBadAckRange
	}
	firstRange, err := br.varInt()
	if err != nil {
		return nil, err
	}
	if firstRange > f.LargestAcked {
		return nil, errBadAckRange
	}
	f.Ranges = make([]AckRange, 0, int(rangeCount)+1)
	f.Ranges = append(f.Ranges, AckRange{
		Smallest: f.LargestAcked - firstRange,
		Largest:  f.LargestAcked,
	})
	prevSmallest := f.LargestAcked - firstRange
	for i := uint64(0); i < rangeCount; i++ {
		gap, err := br.varInt()
		if err != nil {
			return nil, err
		}
		ackLen, err := br.varInt()
		if err != nil {
			return nil, err
		}
		// Gap is the number of unacknowledged packets between ranges.
		if gap+2 > prevSmallest {
			return nil, errBadAckRange
		}
		largest := prevSmallest - gap - 2
		if ackLen > largest {
			return nil, errBadAckRange
		}
		smallest := largest - ackLen
		f.Ranges = append(f.Ranges, AckRange{Smallest: smallest, Largest: largest})
		prevSmallest = smallest
	}
	if typ == frameACKECN {
		if f.ECN.ECT0, err = br.varInt(); err != nil {
			return nil, err
		}
		if f.ECN.ECT1, err = br.varInt(); err != nil {
			return nil, err
		}
		if f.ECN.ECNCE, err = br.varInt(); err != nil {
			return nil, err
		}
		f.ECN.Present = true
	}
	return f, nil
}

// EncodeAckFrame serializes an ACK frame using the given ack_delay_exponent.
// Ranges must be ordered by decreasing packet number with the first one
// containing LargestAcked; ranges must be non-overlapping and sorted.
func EncodeAckFrame(f *AckFrame, ackDelayExponent uint8) ([]byte, error) {
	if ackDelayExponent > maxAckExp {
		return nil, errBadAckDelayExp
	}
	if len(f.Ranges) == 0 {
		return nil, errEmptyAck
	}
	bw := &byteWriter{}
	hasECN := f.ECN.Present
	if hasECN {
		bw.putVarInt(frameACKECN)
	} else {
		bw.putVarInt(frameACK)
	}
	bw.putVarInt(f.LargestAcked)
	bw.putVarInt(f.AckDelayMicrosec >> ackDelayExponent)
	bw.putVarInt(uint64(len(f.Ranges)) - 1)
	first := f.Ranges[0]
	if first.Largest != f.LargestAcked || first.Smallest > first.Largest {
		return nil, errBadAckRange
	}
	bw.putVarInt(first.Largest - first.Smallest)
	prevSmallest := first.Smallest
	for _, r := range f.Ranges[1:] {
		if r.Largest >= prevSmallest || r.Smallest > r.Largest {
			return nil, errBadAckRange
		}
		gap := prevSmallest - r.Largest - 2
		bw.putVarInt(gap)
		bw.putVarInt(r.Largest - r.Smallest)
		prevSmallest = r.Smallest
	}
	if hasECN {
		bw.putVarInt(f.ECN.ECT0)
		bw.putVarInt(f.ECN.ECT1)
		bw.putVarInt(f.ECN.ECNCE)
	}
	if bw.err != nil {
		return nil, bw.err
	}
	return bw.buf, nil
}

// Contains reports whether the frame acknowledges packet number pn.
func (f *AckFrame) Contains(pn uint64) bool {
	for _, r := range f.Ranges {
		if pn <= r.Largest && pn >= r.Smallest {
			return true
		}
	}
	return false
}

type byteReader struct {
	buf []byte
	pos int
}

func (r *byteReader) varInt() (uint64, error) {
	if r.pos >= len(r.buf) {
		return 0, errTruncated
	}
	first := r.buf[r.pos]
	n := 1 << (first >> 6) // 1, 2, 4 or 8 bytes
	if r.pos+n > len(r.buf) {
		return 0, errTruncated
	}
	v := uint64(first&0x3f) << (8 * (n - 1))
	for i := 1; i < n; i++ {
		v |= uint64(r.buf[r.pos+i]) << (8 * (n - 1 - i))
	}
	r.pos += n
	if v > maxVarInt {
		return 0, errBadVarInt
	}
	return v, nil
}

type byteWriter struct {
	buf []byte
	err error
}

func (w *byteWriter) putVarInt(v uint64) {
	if w.err != nil {
		return
	}
	if v > maxVarInt {
		w.err = errBadVarInt
		return
	}
	switch {
	case v < 1<<6:
		w.buf = append(w.buf, byte(v))
	case v < 1<<14:
		w.buf = append(w.buf, byte(0x40|(v>>8)), byte(v))
	case v < 1<<30:
		w.buf = append(w.buf, byte(0x80|(v>>24)), byte(v>>16), byte(v>>8), byte(v))
	default:
		w.buf = append(w.buf,
			byte(0xc0|(v>>56)), byte(v>>48), byte(v>>40), byte(v>>32),
			byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
	}
}

// ensure bits is referenced even on toolchains where future helpers land.
