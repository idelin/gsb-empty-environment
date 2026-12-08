package recover

import "hash/crc32"

// crc32Update feeds p into a rolling CRC-32/IEEE state. It is a stateless
// wrapper so the byte kernel can keep a plain uint32 checksum state with no
// per-segment allocations.
func crc32Update(state uint32, p []byte) uint32 {
	return crc32.Update(state, crc32.IEEETable, p)
}
