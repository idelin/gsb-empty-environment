package tsdb

import "errors"

// errCorruptChunk is returned by chunk iterators when the underlying
// bitstream is truncated or otherwise malformed.
var errCorruptChunk = errors.New("tsdb: corrupt or truncated chunk")

// bstream is a stream of bits with an append-only writer interface.
// It mirrors the bit layout used by Prometheus' tsdb bstream.
type bstream struct {
	stream []byte
	count  uint8 // how many bits can still be written into the last byte
}

func (b *bstream) bytes() []byte { return b.stream }

func (b *bstream) writeBit(bit bool) {
	if b.count == 0 {
		b.stream = append(b.stream, 0)
		b.count = 8
	}
	i := len(b.stream) - 1
	if bit {
		b.stream[i] |= 1 << (b.count - 1)
	}
	b.count--
}

func (b *bstream) writeByte(byt byte) {
	if b.count == 0 {
		b.stream = append(b.stream, 0)
		b.count = 8
	}
	i := len(b.stream) - 1
	// Complete the last byte with the leftmost b.count bits from byt.
	b.stream[i] |= byt >> (8 - b.count)
	// Start a new byte with the rest.
	b.stream = append(b.stream, byt<<b.count)
}

// writeBits writes the nbits least significant bits of u, most
// significant bit first.
func (b *bstream) writeBits(u uint64, nbits int) {
	u <<= 64 - uint(nbits)
	for nbits >= 8 {
		byt := byte(u >> 56)
		b.writeByte(byt)
		u <<= 8
		nbits -= 8
	}
	for nbits > 0 {
		b.writeBit((u>>63)&1 == 1)
		u <<= 1
		nbits--
	}
}

func (b *bstream) writeVarint(x int64) {
	var buf [10]byte
	n := 0
	ux := uint64(x) << 1
	if x < 0 {
		ux = ^ux
	}
	for ux >= 0x80 {
		buf[n] = byte(ux) | 0x80
		ux >>= 7
		n++
	}
	buf[n] = byte(ux)
	n++
	for _, byt := range buf[:n] {
		b.writeByte(byt)
	}
}

func (b *bstream) writeUvarint(x uint64) {
	var buf [10]byte
	n := 0
	for x >= 0x80 {
		buf[n] = byte(x) | 0x80
		x >>= 7
		n++
	}
	buf[n] = byte(x)
	n++
	for _, byt := range buf[:n] {
		b.writeByte(byt)
	}
}

// breader reads bits from a byte slice.
type breader struct {
	stream []byte
	idx    int   // index of the current byte
	count  uint8 // unread bits left in the current byte
}

func newBReader(b []byte) breader {
	return breader{stream: b, idx: 0, count: 8}
}

func (r *breader) readBit() (bool, error) {
	if r.count == 0 {
		r.idx++
		if r.idx >= len(r.stream) {
			return false, errCorruptChunk
		}
		r.count = 8
	}
	d := (r.stream[r.idx] << (8 - r.count)) & 0x80
	r.count--
	return d != 0, nil
}

func (r *breader) readByte() (byte, error) {
	if r.count == 0 {
		r.idx++
		r.count = 8
	}
	if r.idx >= len(r.stream) {
		return 0, errCorruptChunk
	}
	if r.count == 8 {
		r.count = 0
		return r.stream[r.idx], nil
	}
	byt := r.stream[r.idx] << (8 - r.count)
	r.idx++
	if r.idx >= len(r.stream) {
		return 0, errCorruptChunk
	}
	byt |= r.stream[r.idx] >> r.count
	return byt, nil
}

// readBits reads nbits bits, most significant bit first.
func (r *breader) readBits(nbits int) (uint64, error) {
	var u uint64
	for nbits >= 8 {
		byt, err := r.readByte()
		if err != nil {
			return 0, err
		}
		u = (u << 8) | uint64(byt)
		nbits -= 8
	}
	for nbits > 0 {
		bit, err := r.readBit()
		if err != nil {
			return 0, err
		}
		u <<= 1
		if bit {
			u |= 1
		}
		nbits--
	}
	return u, nil
}

func (r *breader) readUvarint() (uint64, error) {
	var x uint64
	var s uint
	for i := 0; ; i++ {
		b, err := r.readByte()
		if err != nil {
			return 0, err
		}
		if b < 0x80 {
			if i > 9 || i == 9 && b > 1 {
				return 0, errCorruptChunk
			}
			return x | uint64(b)<<s, nil
		}
		x |= uint64(b&0x7f) << s
		s += 7
	}
}

func (r *breader) readVarint() (int64, error) {
	ux, err := r.readUvarint()
	if err != nil {
		return 0, err
	}
	x := int64(ux >> 1)
	if ux&1 != 0 {
		x = ^x
	}
	return x, nil
}
