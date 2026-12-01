package ct

import (
	"crypto/sha256"
	"fmt"
	"testing"
)

func merkleLeaves(n int) [][]byte {
	leaves := make([][]byte, n)
	for i := range leaves {
		leaves[i] = []byte(fmt.Sprintf("leaf-%02d", i))
	}
	return leaves
}

func merkleLeafHashes(leaves [][]byte) []Hash {
	hashes := make([]Hash, len(leaves))
	for i, leaf := range leaves {
		hashes[i] = HashLeaf(leaf)
	}
	return hashes
}

func inclusionProof(index, size uint64, hashes []Hash) []Hash {
	if size == 1 {
		return nil
	}
	k := largestPowerOfTwoLessThan(size)
	if index < k {
		p := inclusionProof(index, k, hashes[:k])
		return append(p, MerkleRoot(hashes[k:]))
	}
	p := inclusionProof(index-k, size-k, hashes[k:])
	return append(p, MerkleRoot(hashes[:k]))
}

func consistencyProof(m, n uint64, hashes []Hash, b bool) []Hash {
	if m == n {
		if b {
			return nil
		}
		return []Hash{MerkleRoot(hashes)}
	}
	k := largestPowerOfTwoLessThan(n)
	if m <= k {
		p := consistencyProof(m, k, hashes[:k], b)
		return append(p, MerkleRoot(hashes[k:]))
	}
	p := consistencyProof(m-k, n-k, hashes[k:], false)
	return append(p, MerkleRoot(hashes[:k]))
}

func TestMerkleHashDomainSeparation(t *testing.T) {
	a := HashLeaf([]byte("a"))
	b := HashLeaf([]byte("b"))
	internal := HashNode(a, b)

	if HashLeaf(internal[:]) == internal {
		t.Fatal("internal node hash was accepted as a leaf hash")
	}
	if HashLeaf(append([]byte{0x01}, append(a[:], b[:]...)...)) == internal {
		t.Fatal("second-preimage encoding produced the internal node hash")
	}
	if MerkleRoot(nil) != EmptyHash() {
		t.Fatal("empty tree root mismatch")
	}
}

func testSHA256(parts ...[]byte) Hash {
	var data []byte
	for _, part := range parts {
		data = append(data, part...)
	}
	var out Hash
	sum := sha256.Sum256(data)
	copy(out[:], sum[:])
	return out
}

func TestMerkleRootKnownConstructedValues(t *testing.T) {
	leaf := func(data string) Hash {
		return testSHA256([]byte{0x00}, []byte(data))
	}
	node := func(left, right Hash) Hash {
		return testSHA256([]byte{0x01}, left[:], right[:])
	}

	empty := testSHA256(nil)
	if got := MerkleTreeHash(nil); got != empty {
		t.Fatalf("empty root = %x, want %x", got, empty)
	}

	a, b, c, d, e := leaf("a"), leaf("b"), leaf("c"), leaf("d"), leaf("e")
	if got := MerkleTreeHash([][]byte{[]byte("a")}); got != a {
		t.Fatalf("one-leaf root mismatch")
	}
	if got, want := MerkleTreeHash([][]byte{[]byte("a"), []byte("b")}), node(a, b); got != want {
		t.Fatalf("two-leaf root mismatch")
	}
	if got, want := MerkleTreeHash([][]byte{[]byte("a"), []byte("b"), []byte("c")}), node(node(a, b), c); got != want {
		t.Fatalf("three-leaf root mismatch")
	}
	if got, want := MerkleTreeHash([][]byte{
		[]byte("a"), []byte("b"), []byte("c"), []byte("d"),
	}), node(node(a, b), node(c, d)); got != want {
		t.Fatalf("four-leaf root mismatch")
	}
	if got, want := MerkleTreeHash([][]byte{
		[]byte("a"), []byte("b"), []byte("c"), []byte("d"), []byte("e"),
	}), node(node(node(a, b), node(c, d)), e); got != want {
		t.Fatalf("five-leaf root mismatch")
	}
}

func TestConsistencyProofKnownRFCShape(t *testing.T) {
	leaves := merkleLeaves(4)
	hashes := merkleLeafHashes(leaves)
	leftPair := HashNode(hashes[0], hashes[1])

	proof := consistencyProof(3, 4, hashes, true)
	want := []Hash{hashes[2], hashes[3], leftPair}
	if len(proof) != len(want) {
		t.Fatalf("proof length = %d, want %d", len(proof), len(want))
	}
	for i := range want {
		if proof[i] != want[i] {
			t.Fatalf("proof[%d] = %x, want %x", i, proof[i], want[i])
		}
	}
	if err := VerifyConsistency(3, 4, proof, MerkleRoot(hashes[:3]), MerkleRoot(hashes)); err != nil {
		t.Fatal(err)
	}

	powerOfTwo := consistencyProof(4, 7, merkleLeafHashes(merkleLeaves(7)), true)
	if len(powerOfTwo) != 1 {
		t.Fatalf("power-of-two proof length = %d, want 1", len(powerOfTwo))
	}
}

func TestInclusionProofAllBoundaries(t *testing.T) {
	for n := 1; n <= 40; n++ {
		leaves := merkleLeaves(n)
		hashes := merkleLeafHashes(leaves)
		root := MerkleRoot(hashes)
		for index := 0; index < n; index++ {
			proof := inclusionProof(uint64(index), uint64(n), hashes)
			if err := VerifyInclusion(uint64(index), uint64(n), leaves[index], proof, root); err != nil {
				t.Fatalf("size=%d index=%d: %v", n, index, err)
			}
		}
	}
}

func TestInclusionProofRejectsMalformedPaths(t *testing.T) {
	const n = 7
	leaves := merkleLeaves(n)
	hashes := merkleLeafHashes(leaves)
	root := MerkleRoot(hashes)

	for index := 0; index < n; index++ {
		proof := inclusionProof(uint64(index), n, hashes)

		if err := VerifyInclusion(uint64(index), n, leaves[index], append(proof, Hash{}), root); err == nil {
			t.Fatalf("size=%d index=%d: accepted extra proof node", n, index)
		}
		if len(proof) > 0 {
			if err := VerifyInclusion(uint64(index), n, leaves[index], proof[:len(proof)-1], root); err == nil {
				t.Fatalf("size=%d index=%d: accepted truncated proof", n, index)
			}
			tampered := append([]Hash(nil), proof...)
			tampered[0][0] ^= 0xff
			if err := VerifyInclusion(uint64(index), n, leaves[index], tampered, root); err == nil {
				t.Fatalf("size=%d index=%d: accepted tampered proof", n, index)
			}
		}
	}

	if err := VerifyInclusion(n, n, leaves[0], nil, root); err == nil {
		t.Fatal("accepted out-of-range leaf index")
	}
	if err := VerifyInclusion(0, 0, leaves[0], nil, root); err == nil {
		t.Fatal("accepted zero tree size")
	}
	if err := VerifyInclusion(0, n, []byte("wrong"), inclusionProof(0, n, hashes), root); err == nil {
		t.Fatal("accepted wrong leaf")
	}
	if err := VerifyInclusion(0, n, leaves[0], inclusionProof(0, n, hashes), Hash{}); err == nil {
		t.Fatal("accepted wrong root")
	}
}

func TestInternalNodeCannotMasqueradeAsLeaf(t *testing.T) {
	leaves := [][]byte{[]byte("a"), []byte("b")}
	hashes := merkleLeafHashes(leaves)
	internal := HashNode(hashes[0], hashes[1])

	if MerkleTreeHash(leaves) != internal {
		t.Fatal("two-leaf root mismatch")
	}
	if err := VerifyInclusion(0, 1, internal[:], nil, internal); err == nil {
		t.Fatal("forged internal-node leaf passed inclusion verification")
	}

	rootWithForgedLeaf := HashLeaf(internal[:])
	if err := VerifyInclusion(0, 1, internal[:], nil, rootWithForgedLeaf); err != nil {
		t.Fatalf("legitimate domain-separated leaf failed: %v", err)
	}
}

func TestConsistencyProofAllBoundaries(t *testing.T) {
	for n := 1; n <= 40; n++ {
		leaves := merkleLeaves(n)
		hashes := merkleLeafHashes(leaves)
		for first := 1; first <= n; first++ {
			firstRoot := MerkleRoot(hashes[:first])
			secondRoot := MerkleRoot(hashes)
			proof := consistencyProof(uint64(first), uint64(n), hashes, true)
			if err := VerifyConsistency(uint64(first), uint64(n), proof, firstRoot, secondRoot); err != nil {
				t.Fatalf("first=%d second=%d: %v", first, n, err)
			}
		}
	}
}

func TestConsistencyProofRejectsMalformedPaths(t *testing.T) {
	leaves := merkleLeaves(9)
	hashes := merkleLeafHashes(leaves)
	secondRoot := MerkleRoot(hashes)

	for first := 1; first < len(hashes); first++ {
		firstRoot := MerkleRoot(hashes[:first])
		proof := consistencyProof(uint64(first), uint64(len(hashes)), hashes, true)

		if len(proof) > 0 {
			if err := VerifyConsistency(uint64(first), uint64(len(hashes)), proof[:len(proof)-1], firstRoot, secondRoot); err == nil {
				t.Fatalf("first=%d: accepted truncated consistency proof", first)
			}
			if err := VerifyConsistency(uint64(first), uint64(len(hashes)), append(proof, Hash{}), firstRoot, secondRoot); err == nil {
				t.Fatalf("first=%d: accepted extra consistency node", first)
			}
			tampered := append([]Hash(nil), proof...)
			tampered[0][0] ^= 0x80
			if err := VerifyConsistency(uint64(first), uint64(len(hashes)), tampered, firstRoot, secondRoot); err == nil {
				t.Fatalf("first=%d: accepted tampered consistency proof", first)
			}
		}

		if err := VerifyConsistency(uint64(first), uint64(len(hashes)), proof, Hash{}, secondRoot); err == nil {
			t.Fatalf("first=%d: accepted wrong first root", first)
		}
		if err := VerifyConsistency(uint64(first), uint64(len(hashes)), proof, firstRoot, Hash{}); err == nil {
			t.Fatalf("first=%d: accepted wrong second root", first)
		}
	}
}

func TestConsistencyProofRejectsInvalidSizes(t *testing.T) {
	leaves := merkleLeaves(5)
	hashes := merkleLeafHashes(leaves)
	root := MerkleRoot(hashes)
	proof := consistencyProof(2, 5, hashes, true)

	if err := VerifyConsistency(0, 5, proof, root, root); err == nil {
		t.Fatal("accepted zero first size")
	}
	if err := VerifyConsistency(4, 3, proof, root, root); err == nil {
		t.Fatal("accepted first > second")
	}
	if err := VerifyConsistency(5, 5, []Hash{Hash{}}, root, root); err == nil {
		t.Fatal("accepted non-empty equal-size proof")
	}
	if err := VerifyConsistency(5, 5, nil, root, Hash{}); err == nil {
		t.Fatal("accepted equal-size roots mismatch")
	}
}

func TestConsistencyAcrossPowerOfTwoBoundaries(t *testing.T) {
	leaves := merkleLeaves(32)
	hashes := merkleLeafHashes(leaves)
	for _, pair := range [][2]int{
		{1, 2}, {2, 4}, {4, 8}, {8, 16}, {16, 32},
		{1, 32}, {3, 4}, {3, 5}, {5, 7}, {6, 11},
		{7, 32}, {9, 17}, {17, 31}, {31, 32},
	} {
		firstRoot := MerkleRoot(hashes[:pair[0]])
		secondRoot := MerkleRoot(hashes[:pair[1]])
		proof := consistencyProof(uint64(pair[0]), uint64(pair[1]), hashes[:pair[1]], true)
		if err := VerifyConsistency(uint64(pair[0]), uint64(pair[1]), proof, firstRoot, secondRoot); err != nil {
			t.Fatalf("first=%d second=%d: %v", pair[0], pair[1], err)
		}
	}
}

func TestConsistencyDetectsSplitViewHistoryRewrite(t *testing.T) {
	leaves := merkleLeaves(12)
	hashes := merkleLeafHashes(leaves)
	oldTree := TreeHead{
		TreeSize: 7,
		RootHash: MerkleRoot(hashes[:7]),
	}
	newTree := TreeHead{
		TreeSize: 12,
		RootHash: MerkleRoot(hashes),
	}
	proof := consistencyProof(oldTree.TreeSize, newTree.TreeSize, hashes, true)
	if err := VerifyTreeHeadConsistency(oldTree, newTree, proof); err != nil {
		t.Fatalf("valid append-only proof rejected: %v", err)
	}

	rewritten := append([]byte(nil), leaves[2]...)
	rewritten[0] ^= 0xff
	rewrittenHashes := merkleLeafHashes(append(append(
		append([][]byte(nil), leaves[:2]...),
		rewritten,
	), leaves[3:]...))
	rewrittenNew := TreeHead{
		TreeSize: 12,
		RootHash: MerkleRoot(rewrittenHashes),
	}
	if err := VerifyTreeHeadConsistency(oldTree, rewrittenNew, proof); err == nil {
		t.Fatal("consistency proof accepted a rewritten history entry")
	}
}
