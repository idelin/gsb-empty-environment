package pagedattention

import (
	"crypto/sha256"
	"encoding/binary"
)

func HashBlock(parent BlockHash, tokens []TokenID) BlockHash {
	h := sha256.New()
	_, _ = h.Write(parent[:])
	var raw [4]byte
	for _, tok := range tokens {
		binary.LittleEndian.PutUint32(raw[:], uint32(tok))
		_, _ = h.Write(raw[:])
	}
	var out BlockHash
	copy(out[:], h.Sum(nil))
	return out
}

func PrefixHash(parent BlockHash, tokens []TokenID) BlockHash {
	return HashBlock(parent, tokens)
}

func PrefixHashes(tokens []TokenID, blockSize int) []BlockHash {
	if blockSize <= 0 || len(tokens) < blockSize {
		return nil
	}
	hashes := make([]BlockHash, 0, len(tokens)/blockSize)
	var parent BlockHash
	for start := 0; start+blockSize <= len(tokens); start += blockSize {
		parent = HashBlock(parent, tokens[start:start+blockSize])
		hashes = append(hashes, parent)
	}
	return hashes
}
