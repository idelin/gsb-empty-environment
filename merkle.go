package ct

import (
	"crypto/sha256"
	"errors"
	"fmt"
	"math/bits"
)

// HashSize is the RFC 6962 SHA-256 node hash size.
const HashSize = 32

// Hash is one RFC 6962 Merkle tree node hash.
type Hash [HashSize]byte

var (
	// ErrInvalidInclusionProof indicates a malformed or non-matching audit
	// path.
	ErrInvalidInclusionProof = errors.New("ct: invalid Merkle inclusion proof")

	// ErrInvalidConsistencyProof indicates a malformed or non-matching
	// consistency proof.
	ErrInvalidConsistencyProof = errors.New("ct: invalid Merkle consistency proof")
)

// EmptyHash returns the RFC 6962 Merkle Tree Hash for an empty input list:
// SHA256("") without a domain-separation prefix.
func EmptyHash() Hash {
	return sha256.Sum256(nil)
}

// HashLeaf computes SHA256(0x00 || leaf).
func HashLeaf(leaf []byte) Hash {
	h := sha256.New()
	h.Write([]byte{0x00})
	h.Write(leaf)
	var out Hash
	copy(out[:], h.Sum(nil))
	return out
}

// HashNode computes SHA256(0x01 || left || right).
func HashNode(left, right Hash) Hash {
	h := sha256.New()
	h.Write([]byte{0x01})
	h.Write(left[:])
	h.Write(right[:])
	var out Hash
	copy(out[:], h.Sum(nil))
	return out
}

// MerkleRoot computes MTH from already domain-separated leaf hashes.
func MerkleRoot(leafHashes []Hash) Hash {
	switch len(leafHashes) {
	case 0:
		return EmptyHash()
	case 1:
		return leafHashes[0]
	}
	k := largestPowerOfTwoLessThan(uint64(len(leafHashes)))
	return HashNode(
		MerkleRoot(leafHashes[:int(k)]),
		MerkleRoot(leafHashes[int(k):]),
	)
}

// MerkleTreeHash computes MTH over raw leaf data, applying the RFC 6962
// leaf domain separation to each input.
func MerkleTreeHash(leaves [][]byte) Hash {
	if len(leaves) == 0 {
		return EmptyHash()
	}
	hashes := make([]Hash, len(leaves))
	for i, leaf := range leaves {
		hashes[i] = HashLeaf(leaf)
	}
	return MerkleRoot(hashes)
}

func largestPowerOfTwoLessThan(n uint64) uint64 {
	if n <= 1 {
		return 0
	}
	return uint64(1) << (bits.Len64(n-1) - 1)
}

func inclusionPathLength(index, treeSize uint64) int {
	length := 0
	for treeSize > 1 {
		length++
		k := largestPowerOfTwoLessThan(treeSize)
		if index < k {
			treeSize = k
			continue
		}
		index -= k
		treeSize -= k
	}
	return length
}

// VerifyInclusion verifies an RFC 6962 Merkle Audit Path for raw leaf data.
//
// It requires 0 < treeSize, leafIndex < treeSize, and a proof whose length
// exactly matches the tree shape. Missing or extra hashes are rejected.
func VerifyInclusion(leafIndex, treeSize uint64, leaf []byte, proof []Hash, root Hash) error {
	return VerifyInclusionHash(HashLeaf(leaf), leafIndex, treeSize, proof, root)
}

// VerifyAuditPath is an explicit alias for VerifyInclusion.
func VerifyAuditPath(leafIndex, treeSize uint64, leaf []byte, proof []Hash, root Hash) error {
	return VerifyInclusion(leafIndex, treeSize, leaf, proof, root)
}

// VerifyInclusionProof is an explicit alias for VerifyInclusion.
func VerifyInclusionProof(leafIndex, treeSize uint64, leaf []byte, proof []Hash, root Hash) error {
	return VerifyInclusion(leafIndex, treeSize, leaf, proof, root)
}

// VerifyInclusionHash verifies an RFC 6962 Merkle Audit Path for an already
// domain-separated leaf hash.
func VerifyInclusionHash(leafHash Hash, leafIndex, treeSize uint64, proof []Hash, root Hash) error {
	if treeSize == 0 {
		return fmt.Errorf("%w: tree size is zero", ErrInvalidInclusionProof)
	}
	if leafIndex >= treeSize {
		return fmt.Errorf("%w: leaf index %d >= tree size %d", ErrInvalidInclusionProof, leafIndex, treeSize)
	}
	wantLen := inclusionPathLength(leafIndex, treeSize)
	if len(proof) != wantLen {
		return fmt.Errorf("%w: proof length %d, want %d", ErrInvalidInclusionProof, len(proof), wantLen)
	}

	fn := leafIndex
	sn := treeSize - 1
	r := leafHash
	for _, p := range proof {
		if sn == 0 {
			return fmt.Errorf("%w: extra proof node", ErrInvalidInclusionProof)
		}
		if fn&1 == 1 || fn == sn {
			r = HashNode(p, r)
			if fn&1 == 0 {
				for fn&1 == 0 && fn != 0 {
					fn >>= 1
					sn >>= 1
				}
			}
		} else {
			r = HashNode(r, p)
		}
		fn >>= 1
		sn >>= 1
	}
	if sn != 0 {
		return fmt.Errorf("%w: proof ended before root", ErrInvalidInclusionProof)
	}
	if r != root {
		return fmt.Errorf("%w: reconstructed root does not match", ErrInvalidInclusionProof)
	}
	return nil
}

// VerifyConsistency verifies an RFC 6962 Section 2.1.4 Merkle Consistency
// Proof. firstRoot commits to the first `first` leaves and secondRoot commits
// to the first `second` leaves. The proof must show that the old tree is an
// append-only prefix of the new tree.
func VerifyConsistency(first, second uint64, proof []Hash, firstRoot, secondRoot Hash) error {
	if first == 0 || second == 0 {
		return fmt.Errorf("%w: tree sizes must be positive", ErrInvalidConsistencyProof)
	}
	if first > second {
		return fmt.Errorf("%w: first size %d > second size %d", ErrInvalidConsistencyProof, first, second)
	}
	if first == second {
		if len(proof) != 0 {
			return fmt.Errorf("%w: equal-size proof must be empty", ErrInvalidConsistencyProof)
		}
		if firstRoot != secondRoot {
			return fmt.Errorf("%w: equal-size roots differ", ErrInvalidConsistencyProof)
		}
		return nil
	}

	pos := 0
	prefixRoot, fullRoot, err := verifyConsistencySub(first, second, true, firstRoot, proof, &pos)
	if err != nil {
		return err
	}
	if pos != len(proof) {
		return fmt.Errorf("%w: %d extra proof nodes", ErrInvalidConsistencyProof, len(proof)-pos)
	}
	if prefixRoot != firstRoot {
		return fmt.Errorf("%w: reconstructed first root does not match", ErrInvalidConsistencyProof)
	}
	if fullRoot != secondRoot {
		return fmt.Errorf("%w: reconstructed second root does not match", ErrInvalidConsistencyProof)
	}
	return nil
}

// VerifyConsistencyProof is an explicit alias for VerifyConsistency.
func VerifyConsistencyProof(first, second uint64, proof []Hash, firstRoot, secondRoot Hash) error {
	return VerifyConsistency(first, second, proof, firstRoot, secondRoot)
}

// verifyConsistencySub directly implements RFC 6962 SUBPROOF(m, D[n], b).
//
// b reports whether the caller already knows MTH(D[0:m]) in this subtree. In
// that case knownRoot is that hash; otherwise the proof supplies it. The
// function returns the prefix MTH(D[0:m]) and the full subtree MTH(D[0:n]).
func verifyConsistencySub(m, n uint64, b bool, knownRoot Hash, proof []Hash, pos *int) (Hash, Hash, error) {
	if m == 0 || m > n {
		return Hash{}, Hash{}, fmt.Errorf("%w: invalid subproof sizes %d/%d", ErrInvalidConsistencyProof, m, n)
	}
	if m == n {
		if b {
			return knownRoot, knownRoot, nil
		}
		if *pos >= len(proof) {
			return Hash{}, Hash{}, fmt.Errorf("%w: missing subproof commitment", ErrInvalidConsistencyProof)
		}
		h := proof[*pos]
		*pos = *pos + 1
		return h, h, nil
	}

	k := largestPowerOfTwoLessThan(n)
	if m <= k {
		prefix, leftFull, err := verifyConsistencySub(m, k, b, knownRoot, proof, pos)
		if err != nil {
			return Hash{}, Hash{}, err
		}
		if *pos >= len(proof) {
			return Hash{}, Hash{}, fmt.Errorf("%w: missing right-subtree commitment", ErrInvalidConsistencyProof)
		}
		right := proof[*pos]
		*pos = *pos + 1
		return prefix, HashNode(leftFull, right), nil
	}

	rightPrefix, rightFull, err := verifyConsistencySub(m-k, n-k, false, Hash{}, proof, pos)
	if err != nil {
		return Hash{}, Hash{}, err
	}
	if *pos >= len(proof) {
		return Hash{}, Hash{}, fmt.Errorf("%w: missing left-subtree commitment", ErrInvalidConsistencyProof)
	}
	left := proof[*pos]
	*pos = *pos + 1

	prefix := HashNode(left, rightPrefix)
	if b && prefix != knownRoot {
		return Hash{}, Hash{}, fmt.Errorf("%w: subproof does not bind first root", ErrInvalidConsistencyProof)
	}
	return prefix, HashNode(left, rightFull), nil
}

// TreeHead is the size and root needed to check append-only consistency
// between two Signed Tree Heads.
type TreeHead struct {
	TreeSize uint64
	RootHash Hash
}

// VerifyTreeHeadConsistency checks that first is an append-only prefix of
// second.
func VerifyTreeHeadConsistency(first, second TreeHead, proof []Hash) error {
	return VerifyConsistency(first.TreeSize, second.TreeSize, proof, first.RootHash, second.RootHash)
}
