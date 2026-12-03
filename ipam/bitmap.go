package ipam

import "math/bits"

// bitmap is a sparse set of 128-bit offsets backed by lazily allocated
// 64-bit words. A full /64 IPv6 subnet would require 2^58 words if stored
// densely, so blocks are only created when an address is actually used.
type bitmap struct {
	blocks map[Uint128]uint64
}

func newBitmap() *bitmap {
	return &bitmap{blocks: make(map[Uint128]uint64)}
}

func (b *bitmap) test(offset Uint128) bool {
	word, ok := b.blocks[offset.Rsh(6)]
	if !ok {
		return false
	}
	return word&(uint64(1)<<(offset.Lo&63)) != 0
}

// set marks an offset and returns true when the bit was previously clear.
func (b *bitmap) set(offset Uint128) bool {
	key := offset.Rsh(6)
	bit := uint64(1) << (offset.Lo & 63)
	word := b.blocks[key]
	if word&bit != 0 {
		return false
	}
	b.blocks[key] = word | bit
	return true
}

// clear unmarks an offset and returns true when the bit was previously set.
func (b *bitmap) clear(offset Uint128) bool {
	key := offset.Rsh(6)
	bit := uint64(1) << (offset.Lo & 63)
	word, ok := b.blocks[key]
	if !ok || word&bit == 0 {
		return false
	}
	word &^= bit
	if word == 0 {
		delete(b.blocks, key)
	} else {
		b.blocks[key] = word
	}
	return true
}

func (b *bitmap) count() int {
	total := 0
	for _, word := range b.blocks {
		total += popcount64(word)
	}
	return total
}

func popcount64(x uint64) int {
	return bits.OnesCount64(x)
}
