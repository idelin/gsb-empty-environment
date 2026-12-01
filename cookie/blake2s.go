package cookie

// Pure-Go BLAKE2s-256 (RFC 7693) plus HMAC-BLAKE2s. The project requires
// zero external dependencies and the standard library does not ship
// BLAKE2s, so the small reference compression function is implemented here.
// It is verified against the RFC test vectors and Python's hashlib.blake2s
// in cookie_test.go.

import "encoding/binary"

const (
	blake2sBlockSize = 64
	blake2sSize256   = 32
)

var blake2sIV = [8]uint32{
	0x6A09E667, 0xBB67AE85, 0x3C6EF372, 0xA54FF53A,
	0x510E527F, 0x9B05688C, 0x1F83D9AB, 0x5BE0CD19,
}

// blake2sSigma is the ten round message permutation table from RFC 7693.
var blake2sSigma = [10][16]byte{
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

func blake2sRotr(x uint32, n uint) uint32 { return x>>n | x<<(32-n) }

func blake2sG(v *[16]uint32, a, b, c, d int, x, y uint32) {
	v[a] = v[a] + v[b] + x
	v[d] = blake2sRotr(v[d]^v[a], 16)
	v[c] = v[c] + v[d]
	v[b] = blake2sRotr(v[b]^v[c], 12)
	v[a] = v[a] + v[b] + y
	v[d] = blake2sRotr(v[d]^v[a], 8)
	v[c] = v[c] + v[d]
	v[b] = blake2sRotr(v[b]^v[c], 7)
}

func blake2sCompress(h *[8]uint32, block []byte, counter uint64, final bool) {
	var m [16]uint32
	for i := 0; i < 16; i++ {
		m[i] = binary.LittleEndian.Uint32(block[i*4:])
	}
	var v [16]uint32
	copy(v[:8], h[:])
	copy(v[8:], blake2sIV[:])
	v[12] ^= uint32(counter)
	v[13] ^= uint32(counter >> 32)
	if final {
		v[14] ^= 0xFFFFFFFF
	}
	for round := 0; round < 10; round++ {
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
		h[i] ^= v[i] ^ v[i+8]
	}
}

// blake2s256 computes BLAKE2s-256. When key is non-empty (max 32 bytes) the
// keyed variant is used: the zero-padded key forms the first 64-byte block
// of the logical input. The logical stream is compressed block by block; the
// last block (zero-padded to 64 bytes) carries the final flag and its counter
// is the total number of logical bytes.
func blake2s256(key, data []byte) [blake2sSize256]byte {
	if len(key) > blake2sSize256 {
		panic("cookie: BLAKE2s key exceeds 32 bytes")
	}
	var h [8]uint32
	h = blake2sIV
	// Parameter block word 0 (little-endian): digest length (byte 0),
	// key length (byte 1), fanout=1 (byte 2), depth=1 (byte 3).
	h[0] ^= uint32(blake2sSize256) | uint32(len(key))<<8 | 0x01010000

	// Assemble the logical input: padded key block (keyed mode) then data.
	// All call sites here handle small control-plane messages; a single
	// contiguous buffer keeps the final-block accounting obviously correct.
	var stream []byte
	if len(key) > 0 {
		var keyBlock [blake2sBlockSize]byte
		copy(keyBlock[:], key)
		stream = append(stream, keyBlock[:]...)
	}
	stream = append(stream, data...)

	var block [blake2sBlockSize]byte
	offset := 0
	for {
		n := copy(block[:], stream[offset:])
		offset += n
		final := offset == len(stream)
		blake2sCompress(&h, block[:], uint64(offset), final)
		if final {
			break
		}
		// Reset the staging block so stale tail bytes cannot leak into the
		// next block (copy overwrites the prefix; the remainder is zeroed).
		for i := 0; i < blake2sBlockSize; i++ {
			block[i] = 0
		}
	}

	var out [blake2sSize256]byte
	for i := 0; i < 8; i++ {
		binary.LittleEndian.PutUint32(out[i*4:], h[i])
	}
	return out
}

// hmacBLAKE2s computes HMAC with BLAKE2s-256 as the underlying hash. The
// BLAKE2s block size is 64 bytes and its output is 32 bytes, matching the
// HMAC construction (RFC 2104).
func hmacBLAKE2s(key, message []byte) [blake2sSize256]byte {
	const blockSize = blake2sBlockSize
	var ipad, opad [blockSize]byte
	if len(key) > blockSize {
		digest := blake2s256(nil, key)
		copy(ipad[:], digest[:])
		copy(opad[:], digest[:])
	} else {
		copy(ipad[:], key)
		copy(opad[:], key)
	}
	for i := 0; i < blockSize; i++ {
		ipad[i] ^= 0x36
		opad[i] ^= 0x5c
	}

	inner := make([]byte, 0, blockSize+len(message))
	inner = append(inner, ipad[:]...)
	inner = append(inner, message...)
	innerSum := blake2s256(nil, inner)

	outer := make([]byte, 0, blockSize+blake2sSize256)
	outer = append(outer, opad[:]...)
	outer = append(outer, innerSum[:]...)
	return blake2s256(nil, outer)
}
