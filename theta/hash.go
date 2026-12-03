// Package theta implements a compact, dependency-free Go implementation of
// the Apache DataSketches-style KMV Theta Sketch.
//
// A Theta sketch maps every element to a uniform 64-bit hash and keeps the
// k = 2^lgK smallest hashes.  The normalized position of the k-th smallest
// hash is the dynamic sampling threshold theta.  Because the sketch stores
// hash sets rather than the original elements, the retained sets of two
// sketches can be combined with Union, Intersection and AnotB to perform
// arbitrary Boolean set algebra (A ∪ B, A ∩ B, A \ B) on massive streams
// and across shards.
//
// The package depends only on the Go standard library.
package theta

import (
	"encoding/binary"
	"unsafe"
)

// DefaultSeed is the canonical seed used by the Apache DataSketches Theta
// family (its MurmurHash3 hashing uses seed 9001).  Sketches that share the
// same seed and hash function are the only ones whose retained hash sets may
// be combined meaningfully.
const DefaultSeed uint64 = 9001

// HashFunc maps a byte sequence and a seed to a well-distributed 64-bit hash.
type HashFunc func(data []byte, seed uint64) uint64

const (
	murmurC1 uint64 = 0x87c37b91114253d5
	murmurC2 uint64 = 0x4cf5ad432745937f
)

func rotl64(x uint64, r uint) uint64 {
	return (x << r) | (x >> (64 - r))
}

// fmix64 is the MurmurHash3 finalizer: a fixed additive/xor/multiply mix
// that gives the output full avalanche.
func fmix64(k uint64) uint64 {
	k ^= k >> 33
	k *= 0xff51afd7ed558ccd
	k ^= k >> 33
	k *= 0xc4ceb9fe1a85ec53
	k ^= k >> 33
	return k
}

func murmurMixK1(k uint64) uint64 {
	k *= murmurC1
	k = rotl64(k, 31)
	k *= murmurC2
	return k
}

func murmurMixK2(k uint64) uint64 {
	k *= murmurC2
	k = rotl64(k, 33)
	k *= murmurC1
	return k
}

// Hash64 returns the low 64 bits (h1) of MurmurHash3_x64_128 of data with
// the given 64-bit seed.  The output behaves as an unbiased uniform random
// uint64: every bit has approximately equal probability and two distinct
// inputs collide with probability about 2^-64.
func Hash64(data []byte, seed uint64) uint64 {
	h1 := seed
	h2 := seed

	blocks := len(data) / 16
	for i := 0; i < blocks; i++ {
		block := data[i*16:]
		k1 := binary.LittleEndian.Uint64(block[0:8])
		k2 := binary.LittleEndian.Uint64(block[8:16])

		h1 ^= murmurMixK1(k1)
		h1 = rotl64(h1, 27) + h2
		h1 = h1*5 + 0x52dce729

		h2 ^= murmurMixK2(k2)
		h2 = rotl64(h2, 31) + h1
		h2 = h2*5 + 0x38495ab5
	}

	tail := data[blocks*16:]
	var k1, k2 uint64
	switch len(tail) {
	case 15:
		k2 ^= uint64(tail[14]) << 48
		fallthrough
	case 14:
		k2 ^= uint64(tail[13]) << 40
		fallthrough
	case 13:
		k2 ^= uint64(tail[12]) << 32
		fallthrough
	case 12:
		k2 ^= uint64(tail[11]) << 24
		fallthrough
	case 11:
		k2 ^= uint64(tail[10]) << 16
		fallthrough
	case 10:
		k2 ^= uint64(tail[9]) << 8
		fallthrough
	case 9:
		k2 ^= uint64(tail[8])
		h2 ^= murmurMixK2(k2)
		fallthrough
	case 8:
		k1 ^= uint64(tail[7]) << 56
		fallthrough
	case 7:
		k1 ^= uint64(tail[6]) << 48
		fallthrough
	case 6:
		k1 ^= uint64(tail[5]) << 40
		fallthrough
	case 5:
		k1 ^= uint64(tail[4]) << 32
		fallthrough
	case 4:
		k1 ^= uint64(tail[3]) << 24
		fallthrough
	case 3:
		k1 ^= uint64(tail[2]) << 16
		fallthrough
	case 2:
		k1 ^= uint64(tail[1]) << 8
		fallthrough
	case 1:
		k1 ^= uint64(tail[0])
		h1 ^= murmurMixK1(k1)
	}

	h1 ^= uint64(len(data))
	h2 ^= uint64(len(data))
	h1 += h2
	h2 += h1

	h1 = fmix64(h1)
	h2 = fmix64(h2)
	h1 += h2
	h2 += h1
	return h1
}

// HashString hashes a Go string without an intermediate []byte allocation.
// The returned slice view is only used synchronously inside Hash64.
func HashString(s string, seed uint64) uint64 {
	if s == "" {
		return Hash64(nil, seed)
	}
	return Hash64(unsafe.Slice(unsafe.StringData(s), len(s)), seed)
}

// twoTo64 is the exact float64 representation of 2^64.
const twoTo64 = float64(1<<63) * 2

// Unit maps a 64-bit hash to the normalized coordinate in [0, 1) by dividing
// by the size of the uint64 domain (2^64).  The mapping is monotone and the
// hash behaves like an independent uniform draw on [0, 1); this coordinate is
// the one used for theta thresholds and KMV order-statistic estimation.
func Unit(h uint64) float64 {
	return float64(h) / twoTo64
}

// SeedHash returns the 16-bit seed fingerprint stored by the DataSketches
// compact wire format (little-endian uint16 at offset 6).  It is used by the
// compatible serializer to detect seed mismatches.
func SeedHash(seed uint64) uint16 {
	return uint16(seed ^ (seed >> 16) ^ (seed >> 32) ^ (seed >> 48))
}
