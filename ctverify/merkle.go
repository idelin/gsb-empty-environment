// Package ctverify implements offline cryptographic verification of the
// Certificate Transparency (CT, RFC 6962) data structures: domain-separated
// Merkle Tree Hash inclusion and consistency proofs, Signed Certificate
// Timestamps (SCT v1), Signed Tree Heads (STH), client multi-log SCT policies
// and split-view monitoring. It depends only on the Go standard library.
package ctverify

import (
	"bytes"
	"crypto/sha256"
	"errors"
)

// HashSize is the length in bytes of every RFC 6962 Merkle tree node hash.
const HashSize = sha256.Size

var (
	// ErrInvalidTreeSize is returned when a tree size argument is zero or
	// inconsistent with another supplied size.
	ErrInvalidTreeSize = errors.New("ctverify: invalid tree size")
	// ErrInvalidIndex is returned when a leaf index is out of range.
	ErrInvalidIndex = errors.New("ctverify: leaf index out of range")
	// ErrInvalidProof is returned when an audit/consistency path has the wrong
	// number or size of nodes, or recomputes to a different hash.
	ErrInvalidProof = errors.New("ctverify: invalid Merkle proof")
	// ErrHashMismatch is returned when a recomputed hash does not match the
	// expected root or node.
	ErrHashMismatch = errors.New("ctverify: hash mismatch")
)

// EmptyTreeHash is MTH({}), the hash of an empty tree: SHA-256 of the empty
// input, i.e. e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855.
var EmptyTreeHash = sha256.Sum256(nil)

// HashLeaf applies the RFC 6962 leaf domain separator 0x00 so that a leaf can
// never be confused with an internal node (second-preimage resistance).
func HashLeaf(leaf []byte) [HashSize]byte {
	h := sha256.New()
	h.Write([]byte{0x00})
	h.Write(leaf)
	var out [HashSize]byte
	copy(out[:], h.Sum(nil))
	return out
}

// HashChildren applies the RFC 6962 internal node domain separator 0x01.
func HashChildren(left, right []byte) [HashSize]byte {
	h := sha256.New()
	h.Write([]byte{0x01})
	h.Write(left)
	h.Write(right)
	var out [HashSize]byte
	copy(out[:], h.Sum(nil))
	return out
}

// hashChildrenSlice returns HashChildren as a freshly allocated slice, which
// keeps the iterative verifiers allocation-light and addressable.
func hashChildrenSlice(left, right []byte) []byte {
	out := HashChildren(left, right)
	return out[:]
}

// TreeHeadHash computes MTH over a complete ordered sequence of already
// serialized leaf bytes. It uses the canonical "largest power of two" split
// and the 0x00/0x01 domain-separated hashing rules.
func TreeHeadHash(leaves [][]byte) [HashSize]byte {
	switch len(leaves) {
	case 0:
		return EmptyTreeHash
	case 1:
		return HashLeaf(leaves[0])
	}
	k := largestPowerOfTwoLessThan(len(leaves))
	left := TreeHeadHash(leaves[:k])
	right := TreeHeadHash(leaves[k:])
	return HashChildren(left[:], right[:])
}

// largestPowerOfTwoLessThan returns the greatest power of two strictly smaller
// than n. n must be greater than one.
func largestPowerOfTwoLessThan(n int) int {
	if n < 2 {
		panic("ctverify: largestPowerOfTwoLessThan requires n >= 2")
	}
	k := 1
	for k<<1 < n {
		k <<= 1
	}
	return k
}

// isPowerOfTwo reports whether n is an exact positive power of two.
func isPowerOfTwo(n uint64) bool {
	return n > 0 && n&(n-1) == 0
}

// inclusionPathLength is the number of audit nodes a correctly formed proof
// must contain for a leaf in a tree of the given size. A one-leaf tree has an
// empty path.
func inclusionPathLength(leafIndex, treeSize uint64) int {
	fn := leafIndex
	sn := treeSize - 1
	length := 0
	for sn > 0 {
		if fn&1 == 1 || fn < sn {
			length++
		}
		fn >>= 1
		sn >>= 1
	}
	return length
}

// VerifyInclusionProof checks an RFC 6962 (and RFC 9162) Merkle inclusion
// proof. It recomputes the root from leafHash and auditPath following the exact
// binary left/right placement of the standard algorithm and compares it to
// rootHash. It rejects empty trees, out-of-range indices, and any missing,
// extra, or wrongly sized path node.
func VerifyInclusionProof(leafIndex, treeSize uint64, leafHash, rootHash []byte, auditPath [][]byte) error {
	if treeSize == 0 {
		return ErrInvalidTreeSize
	}
	if leafIndex >= treeSize {
		return ErrInvalidIndex
	}
	if len(leafHash) != HashSize || len(rootHash) != HashSize {
		return ErrInvalidProof
	}
	if want := inclusionPathLength(leafIndex, treeSize); len(auditPath) != want {
		return ErrInvalidProof
	}
	for _, node := range auditPath {
		if len(node) != HashSize {
			return ErrInvalidProof
		}
	}

	fn := leafIndex
	sn := treeSize - 1
	r := append([]byte(nil), leafHash...)
	for _, c := range auditPath {
		switch {
		case fn&1 == 1 || fn == sn:
			// The running hash is a right child: the proof node is its left sibling.
			r = hashChildrenSlice(c, r)
		default:
			// The running hash is a left child: the proof node is its right sibling.
			r = hashChildrenSlice(r, c)
		}
		fn >>= 1
		sn >>= 1
	}
	if !bytes.Equal(r, rootHash) {
		return ErrHashMismatch
	}
	return nil
}

// VerifyConsistencyProof checks an RFC 6962/RFC 9162 Merkle consistency proof
// binding a tree of firstSize leaves with root firstRoot to a later tree of
// secondSize leaves (secondSize >= firstSize) with root secondRoot. It proves
// the second tree extends the first by append-only growth, blocking split-view
// history rewrites.
//
// The supplied proof follows the on-the-wire convention whose first node is
// the old tree root when firstSize is an exact power of two. All three
// firstSize branches are handled: firstSize == secondSize, exact power of two,
// and non-power-of-two.
func VerifyConsistencyProof(firstSize, secondSize uint64, firstRoot, secondRoot []byte, proof [][]byte) error {
	if firstSize == 0 || secondSize == 0 || firstSize > secondSize {
		return ErrInvalidTreeSize
	}
	if len(firstRoot) != HashSize || len(secondRoot) != HashSize {
		return ErrInvalidProof
	}
	for _, node := range proof {
		if len(node) != HashSize {
			return ErrInvalidProof
		}
	}

	// A tree is trivially consistent with itself; the proof must be empty and
	// the two advertised roots identical.
	if firstSize == secondSize {
		if len(proof) != 0 {
			return ErrInvalidProof
		}
		if !bytes.Equal(firstRoot, secondRoot) {
			return ErrHashMismatch
		}
		return nil
	}

	if len(proof) == 0 {
		return ErrInvalidProof
	}

	// Reject any malformed-length proof up front. A power-of-two first size
	// carries the old root as the leading seed; the remainder must exactly
	// equal the recursive sub-proof length.
	seeded := isPowerOfTwo(firstSize)
	wantLen := consistencyPathLength(firstSize, secondSize, seeded)
	if len(proof) != wantLen {
		return ErrInvalidProof
	}

	var (
		oldRoot, newRoot []byte
		rest             [][]byte
	)
	if seeded {
		if !bytes.Equal(proof[0], firstRoot) {
			return ErrHashMismatch
		}
		oldRoot = append([]byte(nil), proof[0]...)
		newRoot = append([]byte(nil), proof[0]...)
		rest = proof[1:]
		var err error
		oldRoot, newRoot, rest, err =
			verifySubproof(firstSize, secondSize, oldRoot, newRoot, rest)
		if err != nil {
			return err
		}
	} else {
		var err error
		oldRoot, newRoot, rest, err =
			verifySubproof(firstSize, secondSize, nil, nil, proof)
		if err != nil {
			return err
		}
	}

	if len(rest) != 0 {
		return ErrInvalidProof
	}
	if !bytes.Equal(oldRoot, firstRoot) {
		return ErrHashMismatch
	}
	if !bytes.Equal(newRoot, secondRoot) {
		return ErrHashMismatch
	}
	return nil
}

// verifySubproof mirrors the RFC 6962-bis SUBPROOF recursion. It consumes the
// proof nodes needed to reconstruct both the old root (fr) and the new root
// (sr) over a tree of n leaves whose first m leaves are shared, returning the
// unconsumed nodes.
func verifySubproof(m, n uint64, fr, sr []byte, proof [][]byte) ([]byte, []byte, [][]byte, error) {
	if m == n {
		if fr != nil {
			// Seeded case: the shared root was supplied before the recursion,
			// so no proof node is consumed here.
			return fr, sr, proof, nil
		}
		if len(proof) == 0 {
			return nil, nil, nil, ErrInvalidProof
		}
		node := proof[0]
		proof = proof[1:]
		// Non-seeded base: this node is the old root, shared by both trees.
		fr = append([]byte(nil), node...)
		sr = append([]byte(nil), node...)
		return fr, sr, proof, nil
	}
	k := largestPowerOfTwoLessThan(int(n))
	ku := uint64(k)
	if m <= ku {
		// Old tree lies wholly in the left subtree; recurse left, then combine
		// with the new-only right subtree commitment.
		var err error
		fr, sr, proof, err = verifySubproof(m, ku, fr, sr, proof)
		if err != nil {
			return nil, nil, nil, err
		}
		if len(proof) == 0 {
			return nil, nil, nil, ErrInvalidProof
		}
		right := proof[0]
		proof = proof[1:]
		sr = hashChildrenSlice(sr, right)
		return fr, sr, proof, nil
	}
	// Old tree spans the split: recurse into the right subtree (with local
	// sizes), then combine both running hashes with the shared left subtree.
	var err error
	fr, sr, proof, err = verifySubproof(m-ku, n-ku, fr, sr, proof)
	if err != nil {
		return nil, nil, nil, err
	}
	if len(proof) == 0 {
		return nil, nil, nil, ErrInvalidProof
	}
	left := proof[0]
	proof = proof[1:]
	fr = hashChildrenSlice(left, fr)
	sr = hashChildrenSlice(left, sr)
	return fr, sr, proof, nil
}

// consistencyPathLength returns the exact on-the-wire proof length.
func consistencyPathLength(m, n uint64, seeded bool) int {
	length := 0
	if seeded {
		length++
	}
	var rec func(mm, nn uint64)
	rec = func(mm, nn uint64) {
		if mm == nn {
			if !seeded {
				length++
			}
			return
		}
		k := uint64(largestPowerOfTwoLessThan(int(nn)))
		if mm <= k {
			rec(mm, k)
			length++
			return
		}
		rec(mm-k, nn-k)
		length++
	}
	rec(m, n)
	return length
}
