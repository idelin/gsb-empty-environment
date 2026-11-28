package xdsbalancer

import (
	"encoding/binary"
	"math/bits"
)

const (
	xxPrime1 uint64 = 11400714785074694791
	xxPrime2 uint64 = 14029467366897019727
	xxPrime3 uint64 = 1609587929392839161
	xxPrime4 uint64 = 9650029242287828579
	xxPrime5 uint64 = 2870177450012600261
)

func xxRound(acc, input uint64) uint64 {
	acc += input * xxPrime2
	acc = bits.RotateLeft64(acc, 31)
	return acc * xxPrime1
}

func xxMergeRound(acc, value uint64) uint64 {
	acc ^= xxRound(0, value)
	return acc*xxPrime1 + xxPrime4
}

// XXHash64 computes xxHash64 with seed zero. It is implemented locally so the
// balancer remains dependency-free while producing stable ring hashes.
func XXHash64(data []byte) uint64 {
	return XXHash64Seed(data, 0)
}

// XXHash64String computes xxHash64 of a string with seed zero.
func XXHash64String(data string) uint64 {
	return XXHash64([]byte(data))
}

// XXHash64Seed computes xxHash64 with an explicit seed.
func XXHash64Seed(data []byte, seed uint64) uint64 {
	var hash uint64
	offset := 0
	length := len(data)

	if length >= 32 {
		v1 := seed + xxPrime1 + xxPrime2
		v2 := seed + xxPrime2
		v3 := seed
		v4 := seed - xxPrime1

		for offset <= length-32 {
			v1 = xxRound(v1, binary.LittleEndian.Uint64(data[offset:]))
			v2 = xxRound(v2, binary.LittleEndian.Uint64(data[offset+8:]))
			v3 = xxRound(v3, binary.LittleEndian.Uint64(data[offset+16:]))
			v4 = xxRound(v4, binary.LittleEndian.Uint64(data[offset+24:]))
			offset += 32
		}

		hash = bits.RotateLeft64(v1, 1) +
			bits.RotateLeft64(v2, 7) +
			bits.RotateLeft64(v3, 12) +
			bits.RotateLeft64(v4, 18)
		hash = xxMergeRound(hash, v1)
		hash = xxMergeRound(hash, v2)
		hash = xxMergeRound(hash, v3)
		hash = xxMergeRound(hash, v4)
	} else {
		hash = seed + xxPrime5
	}

	hash += uint64(length)

	for offset <= length-8 {
		value := xxRound(0, binary.LittleEndian.Uint64(data[offset:]))
		hash ^= value
		hash = bits.RotateLeft64(hash, 27)*xxPrime1 + xxPrime4
		offset += 8
	}

	if offset <= length-4 {
		hash ^= uint64(binary.LittleEndian.Uint32(data[offset:])) * xxPrime1
		hash = bits.RotateLeft64(hash, 23)*xxPrime2 + xxPrime3
		offset += 4
	}

	for offset < length {
		hash ^= uint64(data[offset]) * xxPrime5
		hash = bits.RotateLeft64(hash, 11) * xxPrime1
		offset++
	}

	hash ^= hash >> 33
	hash *= xxPrime2
	hash ^= hash >> 29
	hash *= xxPrime3
	hash ^= hash >> 32
	return hash
}
