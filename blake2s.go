// Package wgverify implements a dependency-free WireGuard-style UDP frame
// verification gate for edge zero-trust tunnel gateways.
//
// The package only uses the Go standard library. It ships a self-contained
// pure-Go BLAKE2s implementation (RFC 7693, output lengths 1..32 bytes,
// optional keying) used by the WireGuard MAC1/MAC2 construction, strict
// parsers for the four WireGuard message types, a TAI64N monotonic
// handshake replay tracker, and an RFC 6479-style 2048-bit transport
// counter sliding window.
package wgverify

import (
	"encoding/binary"
	"errors"
	"hash"
	"math/bits"
)

const (
	// Blake2sBlockSize is the BLAKE2s compression block size in bytes.
	Blake2sBlockSize = 64
	// Blake2s256Size is the default BLAKE2s-256 digest size in bytes.
	Blake2s256Size = 32
	// Blake2s128Size is the BLAKE2s-128 digest size in bytes (MAC width).
	Blake2s128Size = 16
	// blake2sRounds is the number of mixing rounds for BLAKE2s.
	blake2sRounds = 10
)

// blake2sIV are the BLAKE2s initialization vectors (fractional parts of the
// square roots of the first eight primes, truncated to 32 bits).
var blake2sIV = [8]uint32{
	0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
	0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
}

// blake2sSigma is the BLAKE2s message schedule for the ten rounds.
var blake2sSigma = [blake2sRounds][16]byte{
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
}

// ErrInvalidHashSize is returned when a BLAKE2s output length is outside
// the supported 1..32 byte range.
var ErrInvalidHashSize = errors.New("wgverify: blake2s output size must be between 1 and 32")

// ErrInvalidKeyLength is returned when a BLAKE2s key is longer than 64 bytes
// (the BLAKE2s key limit is 32 bytes).
var ErrInvalidKeyLength = errors.New("wgverify: blake2s key must be at most 32 bytes")

// blake2sDigest is a streaming BLAKE2s state. It implements hash.Hash.
//
// Keyed hashing follows the BLAKE2 reference construction: the key is
// declared in the parameter block (key_length) and its bytes are prepended
// to the hashed byte stream inside the block buffer.
type blake2sDigest struct {
	h        [8]uint32
	block    [Blake2sBlockSize]byte
	buffered int
	bytes    uint64 // total bytes of the logical stream compressed/finalized
	outLen   int
	initH    [8]uint32
	key      []byte
}

// NewBLAKE2s returns an unkeyed BLAKE2s digest producing outLen bytes
// (1 <= outLen <= 32). Use NewBLAKE2s256 for the common 32-byte case.
func NewBLAKE2s(outLen int, key []byte) (hash.Hash, error) {
	if outLen < 1 || outLen > Blake2s256Size {
		return nil, ErrInvalidHashSize
	}
	if len(key) > Blake2s256Size {
		return nil, ErrInvalidKeyLength
	}
	d := &blake2sDigest{outLen: outLen}
	// Parameter block word 0: digest_length | key_length<<8 | fanout=1<<16 | depth=1<<24.
	d.h[0] = blake2sIV[0] ^ uint32(outLen) ^ uint32(len(key))<<8 ^ 0x01010000
	d.h[1] = blake2sIV[1]
	d.h[2] = blake2sIV[2]
	d.h[3] = blake2sIV[3]
	d.h[4] = blake2sIV[4]
	d.h[5] = blake2sIV[5]
	d.h[6] = blake2sIV[6]
	d.h[7] = blake2sIV[7]
	d.initH = d.h
	d.key = append([]byte(nil), key...)
	if len(key) > 0 {
		copy(d.block[:], key)
		d.buffered = len(key)
	}
	return d, nil
}

// NewBLAKE2s256 returns an unkeyed streaming BLAKE2s-256 hash.
func NewBLAKE2s256() hash.Hash {
	h, _ := NewBLAKE2s(Blake2s256Size, nil)
	return h
}

// NewBLAKE2s256Keyed returns a keyed streaming BLAKE2s-256 hash.
func NewBLAKE2s256Keyed(key []byte) (hash.Hash, error) {
	return NewBLAKE2s(Blake2s256Size, key)
}

// NewBLAKE2s128Keyed returns a keyed streaming BLAKE2s-128 hash, the MAC
// width used by WireGuard MAC1/MAC2.
func NewBLAKE2s128Keyed(key []byte) (hash.Hash, error) {
	return NewBLAKE2s(Blake2s128Size, key)
}

func (d *blake2sDigest) Write(p []byte) (int, error) {
	written := len(p)
	if d.buffered > 0 {
		if d.buffered+len(p) <= Blake2sBlockSize {
			copy(d.block[d.buffered:], p)
			d.buffered += len(p)
			return written, nil
		}
		need := Blake2sBlockSize - d.buffered
		copy(d.block[d.buffered:], p[:need])
		d.compress(d.block[:], d.bytes+Blake2sBlockSize, false)
		d.bytes += Blake2sBlockSize
		p = p[need:]
		d.buffered = 0
	}
	for len(p) > Blake2sBlockSize {
		d.compress(p[:Blake2sBlockSize], d.bytes+Blake2sBlockSize, false)
		d.bytes += Blake2sBlockSize
		p = p[Blake2sBlockSize:]
	}
	if len(p) > 0 {
		copy(d.block[:], p)
	}
	d.buffered = len(p)
	return written, nil
}

func (d *blake2sDigest) Sum(out []byte) []byte {
	final := *d
	total := final.bytes + uint64(final.buffered)
	// BLAKE2 zero-pads the final block; the last-block flag separates it.
	for i := final.buffered; i < Blake2sBlockSize; i++ {
		final.block[i] = 0
	}
	final.compress(final.block[:], total, true)
	var raw [Blake2s256Size]byte
	for i := 0; i < 8; i++ {
		binary.LittleEndian.PutUint32(raw[4*i:], final.h[i])
	}
	return append(out, raw[:final.outLen]...)
}

func (d *blake2sDigest) Reset() {
	d.h = d.initH
	d.block = [Blake2sBlockSize]byte{}
	d.buffered = 0
	d.bytes = 0
	if len(d.key) > 0 {
		copy(d.block[:], d.key)
		d.buffered = len(d.key)
	}
}

func (d *blake2sDigest) Size() int { return d.outLen }

func (d *blake2sDigest) BlockSize() int { return Blake2sBlockSize }

// compress runs the BLAKE2s compression function on one 64-byte block.
func (d *blake2sDigest) compress(block []byte, counter uint64, last bool) {
	var m [16]uint32
	for i := 0; i < 16; i++ {
		m[i] = binary.LittleEndian.Uint32(block[4*i:])
	}

	var v [16]uint32
	copy(v[0:8], d.h[:])
	copy(v[8:16], blake2sIV[:])
	v[12] ^= uint32(counter)
	v[13] ^= uint32(counter >> 32)
	if last {
		v[14] ^= 0xFFFFFFFF
	}

	for round := 0; round < blake2sRounds; round++ {
		s := blake2sSigma[round]
		blake2sG(&v, 0, 4, 8, 12, m[s[0]], m[s[1]])
		blake2sG(&v, 1, 5, 9, 13, m[s[2]], m[s[3]])
		blake2sG(&v, 2, 6, 10, 14, m[s[4]], m[s[5]])
		blake2sG(&v, 3, 7, 11, 15, m[s[6]], m[s[7]])
		blake2sG(&v, 0, 5, 10, 15, m[s[8]], m[s[9]])
		blake2sG(&v, 1, 6, 11, 12, m[s[10]], m[s[11]])
		blake2sG(&v, 2, 7, 8, 13, m[s[12]], m[s[13]])
		blake2sG(&v, 3, 4, 9, 14, m[s[14]], m[s[15]])
	}

	for i := 0; i < 8; i++ {
		d.h[i] ^= v[i] ^ v[i+8]
	}
}

// blake2sG is the BLAKE2s quarter-round mixing function.
func blake2sG(v *[16]uint32, a, b, c, dIdx int, x, y uint32) {
	v[a] += v[b] + x
	v[dIdx] = bits.RotateLeft32(v[dIdx]^v[a], -16)
	v[c] += v[dIdx]
	v[b] = bits.RotateLeft32(v[b]^v[c], -12)
	v[a] += v[b] + y
	v[dIdx] = bits.RotateLeft32(v[dIdx]^v[a], -8)
	v[c] += v[dIdx]
	v[b] = bits.RotateLeft32(v[b]^v[c], -7)
}

// BLAKE2s256 returns the unkeyed BLAKE2s-256 digest of data.
func BLAKE2s256(data ...[]byte) [Blake2s256Size]byte {
	h := NewBLAKE2s256()
	for _, part := range data {
		_, _ = h.Write(part)
	}
	var out [Blake2s256Size]byte
	copy(out[:], h.Sum(nil))
	return out
}

// BLAKE2s256Keyed returns the keyed BLAKE2s-256 digest of data.
func BLAKE2s256Keyed(key []byte, data ...[]byte) ([Blake2s256Size]byte, error) {
	h, err := NewBLAKE2s256Keyed(key)
	if err != nil {
		return [Blake2s256Size]byte{}, err
	}
	for _, part := range data {
		_, _ = h.Write(part)
	}
	var out [Blake2s256Size]byte
	copy(out[:], h.Sum(nil))
	return out, nil
}

// BLAKE2s128Keyed returns the keyed BLAKE2s-128 digest of data (16 bytes).
func BLAKE2s128Keyed(key []byte, data ...[]byte) ([Blake2s128Size]byte, error) {
	h, err := NewBLAKE2s128Keyed(key)
	if err != nil {
		return [Blake2s128Size]byte{}, err
	}
	for _, part := range data {
		_, _ = h.Write(part)
	}
	var out [Blake2s128Size]byte
	copy(out[:], h.Sum(nil))
	return out, nil
}
