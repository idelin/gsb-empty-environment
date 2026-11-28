package ctverify

import (
	"encoding/hex"
	"testing"
)

func TestEmptyTreeHash(t *testing.T) {
	got := TreeHeadHash(nil)
	want, _ := hex.DecodeString("e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855")
	if !equalBytes(got[:], want) {
		t.Fatalf("empty MTH = %x, want %x", got, want)
	}
	if got != EmptyTreeHash {
		t.Fatal("empty tree hash mismatch with exported constant")
	}
}

func TestTreeHeadHashMatchesReference(t *testing.T) {
	for _, n := range []int{0, 1, 2, 3, 4, 5, 7, 8, 9, 13, 16, 17, 31, 32, 33, 100, 127, 128, 129, 255, 256, 257} {
		leaves := makeLeaves(n)
		got := TreeHeadHash(leaves)
		want := refMTH(leaves)
		if !equalBytes(got[:], want) {
			t.Fatalf("n=%d MTH mismatch: got %x want %x", n, got, want)
		}
	}
}

func TestInclusionProofExhaustive(t *testing.T) {
	for size := uint64(1); size <= 70; size++ {
		leaves := makeLeaves(int(size))
		root := refMTH(leaves)
		for index := uint64(0); index < size; index++ {
			proof := refInclusionProof(leaves, index, size)
			leafHash := refLeafHash(leaves[index])
			if err := VerifyInclusionProof(index, size, leafHash, root, proof); err != nil {
				t.Fatalf("inclusion verify failed size=%d index=%d: %v", size, index, err)
			}
		}
	}
}

func TestInclusionProofRejectsBadInputs(t *testing.T) {
	leaves := makeLeaves(5)
	root := refMTH(leaves)
	proof := refInclusionProof(leaves, 2, 5)
	leafHash := refLeafHash(leaves[2])

	if err := VerifyInclusionProof(2, 0, leafHash, root, proof); err != ErrInvalidTreeSize {
		t.Fatalf("empty tree: got %v want ErrInvalidTreeSize", err)
	}
	if err := VerifyInclusionProof(5, 5, leafHash, root, proof); err != ErrInvalidIndex {
		t.Fatalf("index==size: got %v want ErrInvalidIndex", err)
	}
	if err := VerifyInclusionProof(6, 5, leafHash, root, proof); err != ErrInvalidIndex {
		t.Fatalf("index>size: got %v want ErrInvalidIndex", err)
	}

	extra := append(append([][]byte{}, proof...), make([]byte, HashSize))
	if err := VerifyInclusionProof(2, 5, leafHash, root, extra); err != ErrInvalidProof {
		t.Fatalf("extra node: got %v want ErrInvalidProof", err)
	}
	if err := VerifyInclusionProof(2, 5, leafHash, root, proof[:len(proof)-1]); err != ErrInvalidProof {
		t.Fatalf("missing node: got %v want ErrInvalidProof", err)
	}

	badSize := append([][]byte{}, proof...)
	badSize[0] = make([]byte, HashSize-1)
	if err := VerifyInclusionProof(2, 5, leafHash, root, badSize); err != ErrInvalidProof {
		t.Fatalf("short node: got %v want ErrInvalidProof", err)
	}

	wrongLeaf := flipByte(leafHash)
	if err := VerifyInclusionProof(2, 5, wrongLeaf, root, proof); err != ErrHashMismatch {
		t.Fatalf("tampered leaf: got %v want ErrHashMismatch", err)
	}
	wrongRoot := flipByte(root)
	if err := VerifyInclusionProof(2, 5, leafHash, wrongRoot, proof); err != ErrHashMismatch {
		t.Fatalf("tampered root: got %v want ErrHashMismatch", err)
	}
	badProof := append([][]byte{}, proof...)
	badProof[0] = flipByte(badProof[0])
	if err := VerifyInclusionProof(2, 5, leafHash, root, badProof); err != ErrHashMismatch {
		t.Fatalf("tampered proof: got %v want ErrHashMismatch", err)
	}
}

func TestConsistencyProofExhaustive(t *testing.T) {
	const max = 70
	leaves := makeLeaves(max)
	for n := uint64(1); n <= max; n++ {
		newRoot := refMTH(leaves[:n])
		for m := uint64(1); m <= n; m++ {
			oldRoot := refMTH(leaves[:m])
			proof := refConsistencyProof(leaves, m, n)
			if err := VerifyConsistencyProof(m, n, oldRoot, newRoot, proof); err != nil {
				t.Fatalf("consistency verify failed m=%d n=%d: %v", m, n, err)
			}
		}
	}
}

func TestConsistencyProofBranches(t *testing.T) {
	leaves := makeLeaves(40)
	cases := []struct{ m, n uint64 }{
		{1, 1},
		{1, 2},
		{2, 3},
		{4, 8},
		{8, 17},
		{3, 4},
		{5, 8},
		{6, 8},
		{7, 8},
		{13, 40},
	}
	for _, tc := range cases {
		oldRoot := refMTH(leaves[:tc.m])
		newRoot := refMTH(leaves[:tc.n])
		proof := refConsistencyProof(leaves, tc.m, tc.n)
		if err := VerifyConsistencyProof(tc.m, tc.n, oldRoot, newRoot, proof); err != nil {
			t.Fatalf("case %+v failed: %v", tc, err)
		}
	}
}

func TestConsistencyProofRejectsTamperedHistory(t *testing.T) {
	leaves := makeLeaves(10)
	const m, n = uint64(4), uint64(10)
	goodOldRoot := refMTH(leaves[:m])
	newRoot := refMTH(leaves[:n])
	proof := refConsistencyProof(leaves, m, n)

	tampered := make([][]byte, len(leaves))
	copy(tampered, leaves)
	tampered[1] = []byte("evil-rewritten-leaf")
	badOldRoot := refMTH(tampered[:m])
	if err := VerifyConsistencyProof(m, n, badOldRoot, newRoot, proof); err == nil {
		t.Fatal("expected consistency failure for tampered history, got nil")
	}

	badProof := append([][]byte{}, proof...)
	badProof[len(badProof)-1] = flipByte(badProof[len(badProof)-1])
	if err := VerifyConsistencyProof(m, n, goodOldRoot, newRoot, badProof); err == nil {
		t.Fatal("expected consistency failure for tampered proof node, got nil")
	}
}

func TestConsistencyProofRejectsMalformed(t *testing.T) {
	leaves := makeLeaves(8)
	root4 := refMTH(leaves[:4])
	root8 := refMTH(leaves[:8])

	if err := VerifyConsistencyProof(0, 8, root4, root8, nil); err != ErrInvalidTreeSize {
		t.Fatalf("zero m: got %v", err)
	}
	if err := VerifyConsistencyProof(8, 4, root8, root4, nil); err != ErrInvalidTreeSize {
		t.Fatalf("m>n: got %v", err)
	}
	if err := VerifyConsistencyProof(4, 8, root4, root8, nil); err != ErrInvalidProof {
		t.Fatalf("empty proof m<n: got %v", err)
	}
	if err := VerifyConsistencyProof(4, 4, root4, root4, [][]byte{make([]byte, HashSize)}); err != ErrInvalidProof {
		t.Fatalf("non-empty equal-size proof: got %v", err)
	}
	if err := VerifyConsistencyProof(4, 4, root4, flipByte(root4), nil); err != ErrHashMismatch {
		t.Fatalf("equal-size different roots: got %v", err)
	}
	proof := refConsistencyProof(leaves, 4, 8)
	extra := append(append([][]byte{}, proof...), make([]byte, HashSize))
	if err := VerifyConsistencyProof(4, 8, root4, root8, extra); err == nil {
		t.Fatal("expected failure for extra proof node")
	}
}

func TestConsistencyProofWrongHashSizes(t *testing.T) {
	leaves := makeLeaves(6)
	root2 := refMTH(leaves[:2])
	root6 := refMTH(leaves[:6])
	proof := refConsistencyProof(leaves, 2, 6)

	if err := VerifyConsistencyProof(2, 6, root2[:16], root6, proof); err != ErrInvalidProof {
		t.Fatalf("short old root: got %v", err)
	}
	badNode := append([][]byte{}, proof...)
	badNode[0] = make([]byte, HashSize+1)
	if err := VerifyConsistencyProof(2, 6, root2, root6, badNode); err != ErrInvalidProof {
		t.Fatalf("oversized proof node: got %v", err)
	}
	if err := VerifyInclusionProof(0, 1, make([]byte, 10), root6, nil); err != ErrInvalidProof {
		t.Fatalf("short leaf hash: got %v", err)
	}
}

func TestSingleLeafTree(t *testing.T) {
	leaves := makeLeaves(1)
	root := refMTH(leaves)
	if err := VerifyInclusionProof(0, 1, refLeafHash(leaves[0]), root, nil); err != nil {
		t.Fatalf("single-leaf inclusion: %v", err)
	}
	// A non-empty path for a single leaf is invalid.
	if err := VerifyInclusionProof(0, 1, refLeafHash(leaves[0]), root, [][]byte{make([]byte, HashSize)}); err != ErrInvalidProof {
		t.Fatalf("single-leaf with extra node: got %v", err)
	}
	// Identical single-leaf trees are trivially consistent with an empty proof.
	if err := VerifyConsistencyProof(1, 1, root, root, nil); err != nil {
		t.Fatalf("single-leaf consistency: %v", err)
	}
}

// TestDomainSeparationPrefixConfusion proves an internal node cannot be
// reinterpreted as a leaf: hashing an internal node's payload with the 0x00
// leaf prefix never equals the 0x01 internal hash.
func TestDomainSeparationPrefixConfusion(t *testing.T) {
	left := HashLeaf([]byte("left"))
	right := HashLeaf([]byte("right"))
	internal := HashChildren(left[:], right[:])

	// Attacker crafts "leaf bytes" equal to left||right and hopes the leaf hash
	// collides with the internal node.
	forgedLeafInput := make([]byte, 0, 2*HashSize)
	forgedLeafInput = append(forgedLeafInput, left[:]...)
	forgedLeafInput = append(forgedLeafInput, right[:]...)
	forgedLeaf := HashLeaf(forgedLeafInput)

	if forgedLeaf == internal {
		t.Fatal("second-preimage collision: leaf hash equals internal hash")
	}

	// An inclusion proof presenting the internal node as the leaf hash must be
	// rejected even with a structurally valid path.
	leaves := makeLeaves(4)
	root := refMTH(leaves)
	proof := refInclusionProof(leaves, 0, 4)
	if err := VerifyInclusionProof(0, 4, internal[:], root, proof); err == nil {
		t.Fatal("internal node accepted as a leaf hash")
	}

	// And a forged proof that swaps a 0x01 node for a 0x00 preimage fails.
	badProof := append([][]byte{}, proof...)
	leafPreimage := HashLeaf(badProof[0])
	badProof[0] = leafPreimage[:]
	if err := VerifyInclusionProof(0, 4, refLeafHash(leaves[0]), root, badProof); err == nil {
		t.Fatal("domain-separator-swapped proof node accepted")
	}
}
