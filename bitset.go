package wfg

// bitset is a compact []uint64-backed set of indices.
type bitset []uint64

func bitsetWords(n int) int {
	return (n + 63) / 64
}

func newBitset(n int) bitset {
	return make(bitset, bitsetWords(n))
}

func (b bitset) set(i int) {
	b[i>>6] |= uint64(1) << (uint(i) & 63)
}

func (b bitset) get(i int) bool {
	return b[i>>6]&(uint64(1)<<(uint(i)&63)) != 0
}

func (b bitset) or(src bitset) {
	for i := range b {
		b[i] |= src[i]
	}
}

func bitsetEqual(a, b bitset) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}

func fullBitset(n int) bitset {
	b := newBitset(n)
	for i := 0; i < n; i++ {
		b.set(i)
	}
	return b
}
