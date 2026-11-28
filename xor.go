package tsdb

import (
	"encoding/binary"
	"errors"
	"math"
	"math/bits"
)

// StaleNaN is the special IEEE-754 quiet NaN bit pattern Prometheus uses
// to mark a series as stale. The XOR encoding preserves it bit-exactly.
const StaleNaN uint64 = 0x7ff0000000000002

// IsStaleNaN reports whether v is the Prometheus stale marker.
func IsStaleNaN(v float64) bool { return math.Float64bits(v) == StaleNaN }

// ErrNonEmptyChunk is returned when creating an appender for a chunk
// that already contains samples.
var ErrNonEmptyChunk = errors.New("tsdb: appender requires an empty chunk")

// XORChunk is a Prometheus-compatible Gorilla chunk: the first sample is
// stored as varint timestamp + 64-bit float, the second as uvarint time
// delta + XOR-encoded value, and subsequent samples use variable-length
// delta-of-delta timestamps and XOR-encoded values. The first two bytes
// of the chunk hold the big-endian sample count.
type XORChunk struct {
	b   bstream
	num uint16
}

// NewXORChunk returns an empty chunk ready for appending.
func NewXORChunk() *XORChunk {
	return &XORChunk{b: bstream{stream: make([]byte, 2, 128)}}
}

// XORChunkFromBytes wraps raw chunk bytes (as produced by Bytes) for
// reading.
func XORChunkFromBytes(b []byte) (*XORChunk, error) {
	if len(b) < 2 {
		return nil, errCorruptChunk
	}
	return &XORChunk{
		b:   bstream{stream: b},
		num: binary.BigEndian.Uint16(b),
	}, nil
}

// Bytes returns the encoded chunk bytes.
func (c *XORChunk) Bytes() []byte { return c.b.bytes() }

// NumSamples returns the number of samples in the chunk.
func (c *XORChunk) NumSamples() int { return int(c.num) }

// Appender returns an appender for an empty chunk. Samples must be
// appended with strictly increasing timestamps.
func (c *XORChunk) Appender() (*XORAppender, error) {
	if c.num != 0 {
		return nil, ErrNonEmptyChunk
	}
	return &XORAppender{c: c, leading: 0xff}, nil
}

// XORAppender appends samples to an XORChunk.
type XORAppender struct {
	c *XORChunk

	t      int64
	v      float64
	tDelta uint64

	leading  uint8
	trailing uint8
}

// bitRange reports whether x fits in nbits bits using Prometheus'
// asymmetric signed range: -((1<<(nbits-1))-1) <= x <= 1<<(nbits-1).
func bitRange(x int64, nbits uint8) bool {
	return -((1<<(nbits-1))-1) <= x && x <= 1<<(nbits-1)
}

// Append adds a sample. Timestamps must be strictly increasing.
func (a *XORAppender) Append(t int64, v float64) {
	switch a.c.num {
	case 0:
		a.c.b.writeVarint(t)
		a.c.b.writeBits(math.Float64bits(v), 64)
	case 1:
		tDelta := uint64(t - a.t)
		a.c.b.writeUvarint(tDelta)
		a.tDelta = tDelta
		a.writeVDelta(v)
	default:
		tDelta := uint64(t - a.t)
		dod := int64(tDelta - a.tDelta)
		switch {
		case dod == 0:
			a.c.b.writeBit(false)
		case bitRange(dod, 14):
			a.c.b.writeBits(0b10, 2)
			a.c.b.writeBits(uint64(dod), 14)
		case bitRange(dod, 17):
			a.c.b.writeBits(0b110, 3)
			a.c.b.writeBits(uint64(dod), 17)
		case bitRange(dod, 20):
			a.c.b.writeBits(0b1110, 4)
			a.c.b.writeBits(uint64(dod), 20)
		default:
			a.c.b.writeBits(0b1111, 4)
			a.c.b.writeBits(uint64(dod), 64)
		}
		a.tDelta = tDelta
		a.writeVDelta(v)
	}
	a.t = t
	a.v = v
	a.c.num++
	binary.BigEndian.PutUint16(a.c.b.bytes(), a.c.num)
}

// writeVDelta encodes v relative to the previous value using the
// Gorilla XOR scheme: a single 0 bit when unchanged, otherwise a 1 bit
// followed by either reuse of the previous leading/trailing-zero window
// (0 bit) or a new window (1 bit + 5-bit leading zeros + 6-bit
// significant-bits length, where 0 means 64).
func (a *XORAppender) writeVDelta(v float64) {
	vDelta := math.Float64bits(v) ^ math.Float64bits(a.v)
	if vDelta == 0 {
		a.c.b.writeBit(false)
		return
	}
	a.c.b.writeBit(true)

	leading := uint8(bits.LeadingZeros64(vDelta))
	trailing := uint8(bits.TrailingZeros64(vDelta))
	// Clamp leading to 31 so it always fits into 5 bits.
	if leading >= 32 {
		leading = 31
	}

	if a.leading != 0xff && leading >= a.leading && trailing >= a.trailing {
		// The delta fits into the previous window.
		a.c.b.writeBit(false)
		a.c.b.writeBits(vDelta>>a.trailing, 64-int(a.leading)-int(a.trailing))
		return
	}
	a.leading, a.trailing = leading, trailing

	a.c.b.writeBit(true)
	a.c.b.writeBits(uint64(leading), 5)
	sigbits := 64 - leading - trailing
	// sigbits == 64 is stored as 0 in the 6-bit field; the decoder
	// maps 0 back to 64.
	a.c.b.writeBits(uint64(sigbits), 6)
	a.c.b.writeBits(vDelta>>trailing, int(sigbits))
}

// Iterator returns an iterator over the chunk's samples.
func (c *XORChunk) Iterator() Iterator {
	return &xorIterator{
		br:       newBReader(c.b.bytes()[2:]),
		numTotal: binary.BigEndian.Uint16(c.b.bytes()),
	}
}

type xorIterator struct {
	br       breader
	numTotal uint16
	numRead  uint16

	t   int64
	v   float64
	err error

	leading  uint8
	trailing uint8

	tDelta uint64
}

func (it *xorIterator) At() (int64, float64) { return it.t, it.v }

func (it *xorIterator) Err() error { return it.err }

func (it *xorIterator) Next() bool {
	if it.err != nil || it.numRead == it.numTotal {
		return false
	}
	switch it.numRead {
	case 0:
		t, err := it.br.readVarint()
		if err != nil {
			it.err = err
			return false
		}
		v, err := it.br.readBits(64)
		if err != nil {
			it.err = err
			return false
		}
		it.t = t
		it.v = math.Float64frombits(v)
		it.numRead++
		return true
	case 1:
		tDelta, err := it.br.readUvarint()
		if err != nil {
			it.err = err
			return false
		}
		it.tDelta = tDelta
		it.t += int64(tDelta)
		return it.readValue()
	default:
		var d byte
		for i := 0; i < 4; i++ {
			d <<= 1
			bit, err := it.br.readBit()
			if err != nil {
				it.err = err
				return false
			}
			if !bit {
				break
			}
			d |= 1
		}
		var sz uint8
		var dod int64
		switch d {
		case 0b0:
			// dod == 0
		case 0b10:
			sz = 14
		case 0b110:
			sz = 17
		case 0b1110:
			sz = 20
		case 0b1111:
			dodBits, err := it.br.readBits(64)
			if err != nil {
				it.err = err
				return false
			}
			dod = int64(dodBits)
		}
		if sz != 0 {
			dodBits, err := it.br.readBits(int(sz))
			if err != nil {
				it.err = err
				return false
			}
			if dodBits > 1<<(sz-1) {
				dodBits -= 1 << sz
			}
			dod = int64(dodBits)
		}
		it.tDelta = uint64(int64(it.tDelta) + dod)
		it.t += int64(it.tDelta)
		return it.readValue()
	}
}

func (it *xorIterator) readValue() bool {
	bit, err := it.br.readBit()
	if err != nil {
		it.err = err
		return false
	}
	if bit {
		bit, err = it.br.readBit()
		if err != nil {
			it.err = err
			return false
		}
		if bit {
			// New leading/trailing-zero window.
			leading, err := it.br.readBits(5)
			if err != nil {
				it.err = err
				return false
			}
			mbits, err := it.br.readBits(6)
			if err != nil {
				it.err = err
				return false
			}
			it.leading = uint8(leading)
			m := uint8(mbits)
			if m == 0 {
				m = 64
			}
			it.trailing = 64 - it.leading - m
		}
		vbits := math.Float64bits(it.v)
		xbits, err := it.br.readBits(int(64 - it.leading - it.trailing))
		if err != nil {
			it.err = err
			return false
		}
		vbits ^= xbits << it.trailing
		it.v = math.Float64frombits(vbits)
	}
	it.numRead++
	return true
}
