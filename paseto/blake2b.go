package paseto

import (
	"encoding/binary"
	"errors"
)

// BLAKE2b is implemented from scratch per RFC 7693. This implementation only
// needs unkeyed hashing and keyed MACs (both used by PASETO/PASERK v4), but
// supports arbitrary digest sizes 1..64 and keys up to 64 bytes so the same
// code produces BLAKE2b-256 (32-byte output) and BLAKE2b-264 (33-byte output).

var (
	blake2bIV = [8]uint64{
		0x6a09e667f3bcc908, 0xbb67ae8584caa73b,
		0x3c6ef372fe94f82b, 0xa54ff53a5f1d36f1,
		0x510e527fade682d1, 0x9b05688c2b3e6c1f,
		0x1f83d9abfb41bd6b, 0x5be0cd19137e2179,
	}

	// SIGMA, the permutation applied for each of the 12 rounds.
	blake2bSigma = [12][16]byte{
		{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
		{14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
		{11, 8, 12, 0, 5, 2, 15, 13, 10, 14, 3, 6, 7, 1, 9, 4},
		{7, 9, 3, 1, 13, 12, 11, 14, 2, 6, 5, 10, 4, 0, 15, 8},
		{9, 0, 5, 7, 2, 4, 10, 15, 14, 1, 11, 12, 6, 8, 3, 13},
		{2, 12, 6, 10, 0, 11, 8, 3, 4, 13, 7, 5, 15, 14, 1, 9},
		{12, 5, 1, 15, 14, 13, 4, 10, 0, 7, 6, 3, 9, 2, 8, 11},
		{13, 11, 7, 14, 12, 1, 3, 9, 5, 0, 15, 4, 8, 6, 2, 10},
		{6, 15, 14, 9, 11, 3, 0, 8, 12, 2, 13, 7, 1, 4, 10, 5},
		{10, 2, 8, 4, 7, 6, 1, 5, 15, 11, 9, 14, 3, 12, 13, 0},
		{0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15},
		{14, 10, 4, 8, 9, 15, 13, 6, 1, 12, 0, 2, 11, 7, 5, 3},
	}
)

const blake2bBlockSize = 128

type blake2bState struct {
	h      [8]uint64
	t      uint64 // total number of compressed input bytes (counter)
	buf    [blake2bBlockSize]byte
	buflen int
	size   int
	keyLen int
}

func newBlake2b(size int, key []byte) (*blake2bState, error) {
	if size < 1 || size > 64 {
		return nil, errors.New("paseto: BLAKE2b digest size must be between 1 and 64 bytes")
	}
	if len(key) > 64 {
		return nil, errors.New("paseto: BLAKE2b key must not exceed 64 bytes")
	}
	s := &blake2bState{size: size, keyLen: len(key)}
	s.h = blake2bIV

	// Parameter block: digest byte length, key byte length, fanout=1, depth=1.
	p := make([]byte, 64)
	p[0] = byte(size)
	p[1] = byte(len(key))
	p[2] = 1
	p[3] = 1
	for i := 0; i < 8; i++ {
		s.h[i] ^= binary.LittleEndian.Uint64(p[i*8 : i*8+8])
	}

	// A keyed hash pads the key out to a full block and feeds it first.
	if len(key) > 0 {
		copy(s.buf[:], key)
		s.buflen = blake2bBlockSize
		// The padded key block is the first 128 bytes of the hashed stream, so
		// the offset counter starts at one block (RFC 7693, section 3.2).
		s.t = blake2bBlockSize
	}
	return s, nil
}

func rotr64(x uint64, n uint) uint64 { return (x >> n) | (x << (64 - n)) }

// g is the BLAKE2b mixing function.
func g(v *[16]uint64, a, b, c, d int, x, y uint64) {
	v[a] = v[a] + v[b] + x
	v[d] = rotr64(v[d]^v[a], 32)
	v[c] = v[c] + v[d]
	v[b] = rotr64(v[b]^v[c], 24)
	v[a] = v[a] + v[b] + y
	v[d] = rotr64(v[d]^v[a], 16)
	v[c] = v[c] + v[d]
	v[b] = rotr64(v[b]^v[c], 63)
}

func (s *blake2bState) compress(block []byte, last bool) {
	var m [16]uint64
	for i := 0; i < 16; i++ {
		m[i] = binary.LittleEndian.Uint64(block[i*8 : i*8+8])
	}

	var v [16]uint64
	copy(v[0:8], s.h[:])
	copy(v[8:16], blake2bIV[:])
	v[12] ^= s.t
	v[13] ^= 0
	if last {
		v[14] = ^v[14]
	}
	for r := 0; r < 12; r++ {
		sig := &blake2bSigma[r]
		g(&v, 0, 4, 8, 12, m[sig[0]], m[sig[1]])
		g(&v, 1, 5, 9, 13, m[sig[2]], m[sig[3]])
		g(&v, 2, 6, 10, 14, m[sig[4]], m[sig[5]])
		g(&v, 3, 7, 11, 15, m[sig[6]], m[sig[7]])
		g(&v, 0, 5, 10, 15, m[sig[8]], m[sig[9]])
		g(&v, 1, 6, 11, 12, m[sig[10]], m[sig[11]])
		g(&v, 2, 7, 8, 13, m[sig[12]], m[sig[13]])
		g(&v, 3, 4, 9, 14, m[sig[14]], m[sig[15]])
	}

	for i := 0; i < 8; i++ {
		s.h[i] ^= v[i] ^ v[i+8]
	}
}

func (s *blake2bState) write(p []byte) {
	for len(p) > 0 {
		if s.buflen == blake2bBlockSize {
			// Flush a block completed earlier (the padded key block of a keyed
			// hash, or the tail of a previous write) before new bytes arrive.
			s.compress(s.buf[:], false)
			s.buflen = 0
		}
		n := copy(s.buf[s.buflen:], p)
		s.buflen += n
		// The counter tracks total stream length; only real input bytes are
		// added here because the key block was counted at initialization.
		s.t += uint64(n)
		p = p[n:]
	}
}

func (s *blake2bState) sum() []byte {
	// Compress the buffered remainder as the final (possibly zero-length)
	// block. The counter already equals the total message length.
	var block [blake2bBlockSize]byte
	copy(block[:], s.buf[:s.buflen])
	s.compress(block[:], true)

	out := make([]byte, 64)
	for i := 0; i < 8; i++ {
		binary.LittleEndian.PutUint64(out[i*8:], s.h[i])
	}
	return out[:s.size]
}

// blake2bSum returns an unkeyed BLAKE2b digest of the requested length.
func blake2bSum(size int, data ...[]byte) []byte {
	h, err := newBlake2b(size, nil)
	if err != nil {
		panic(err)
	}
	for _, chunk := range data {
		h.write(chunk)
	}
	return h.sum()
}

// blake2bMAC returns a keyed BLAKE2b MAC of the requested length.
func blake2bMAC(size int, key []byte, data ...[]byte) []byte {
	h, err := newBlake2b(size, key)
	if err != nil {
		panic(err)
	}
	for _, chunk := range data {
		h.write(chunk)
	}
	return h.sum()
}

// blake2bMAC256 is BLAKE2b-256 in keyed mode (the PASETO v4.local tag/Ak).
func blake2bMAC256(key []byte, data ...[]byte) []byte {
	return blake2bMAC(32, key, data...)
}

// blake2bMAC512 is BLAKE2b-512 in keyed mode (the PASETO v4.local KDF).
func blake2bMAC512(key []byte, data ...[]byte) []byte {
	return blake2bMAC(64, key, data...)
}
