package ctverify

import (
	"crypto/sha256"
	"fmt"
)

// Independent RFC 6962 reference implementation used only by the tests.

func refLeafHash(data []byte) []byte {
	h := sha256.New()
	h.Write([]byte{0x00})
	h.Write(data)
	return h.Sum(nil)
}

func refNodeHash(left, right []byte) []byte {
	h := sha256.New()
	h.Write([]byte{0x01})
	h.Write(left)
	h.Write(right)
	return h.Sum(nil)
}

// refMTH is an independent recursive MTH using the largest-power-of-two split.
func refMTH(leaves [][]byte) []byte {
	if len(leaves) == 0 {
		out := sha256.Sum256(nil)
		return out[:]
	}
	if len(leaves) == 1 {
		return refLeafHash(leaves[0])
	}
	k := 1
	for k<<1 < len(leaves) {
		k <<= 1
	}
	return refNodeHash(refMTH(leaves[:k]), refMTH(leaves[k:]))
}

// refInclusionProof is an independent recursive audit-path generator built on
// the canonical largest-power-of-two tree split.
func refInclusionProof(leaves [][]byte, index, size uint64) [][]byte {
	if size == 1 {
		return nil
	}
	k := uint64(1)
	for k<<1 < size {
		k <<= 1
	}
	if index < k {
		// Leaf is in the left subtree; append the whole right subtree hash.
		return append(refInclusionProof(leaves[:k], index, k), refMTH(leaves[k:]))
	}
	// Leaf is in the right subtree; append the whole left subtree hash and
	// recurse with a local index.
	return append(refInclusionProof(leaves[k:], index-k, size-k), refMTH(leaves[:k]))
}

// refConsistencyProof emits the on-the-wire convention (old root first when m
// is an exact power of two).
func refConsistencyProof(leaves [][]byte, m, n uint64) [][]byte {
	if m == n {
		return nil
	}
	if isPowerOfTwo(m) {
		// The seed (old root) is the first on-the-wire node; then continue with
		// the sub-proof over the remaining leaves without re-adding it.
		return append([][]byte{refMTH(leaves[:m])}, refSubproof(leaves[:n], m, n, true)...)
	}
	return refSubproof(leaves[:n], m, n, false)
}

// refSubproof mirrors the RFC 6962-bis SUBPROOF recursion. When skipBase is set
// the m==n base node is omitted because it was already supplied as the seed.
func refSubproof(leaves [][]byte, m, n uint64, skipBase bool) [][]byte {
	if m == n {
		if skipBase {
			return nil
		}
		return [][]byte{refMTH(leaves[:n])}
	}
	k := uint64(1)
	for k<<1 < n {
		k <<= 1
	}
	if m <= k {
		return append(refSubproof(leaves[:k], m, k, skipBase), refMTH(leaves[k:n]))
	}
	return append(refSubproof(leaves[k:n], m-k, n-k, skipBase), refMTH(leaves[:k]))
}

func makeLeaves(n int) [][]byte {
	leaves := make([][]byte, n)
	for i := range leaves {
		leaves[i] = []byte(fmt.Sprintf("leaf-data-%04d", i))
	}
	return leaves
}

func equalBytes(a, b []byte) bool {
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

func flipByte(in []byte) []byte {
	out := append([]byte(nil), in...)
	out[0] ^= 0xff
	return out
}
