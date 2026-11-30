package crush

// Straw2Score returns -ln(hash/2^32) in Q32.32 for one straw2 draw.  Smaller
// scores are preferred; dividing by the item weight gives the complete straw2
// comparison.  The function is exported primarily for deterministic
// diagnostics and cross-implementation conformance tests.
func Straw2Score(x uint32, itemID, retry int) uint64 {
	return negativeLogHash(Hash32x3(x, uint32(itemID), uint32(retry)))
}
