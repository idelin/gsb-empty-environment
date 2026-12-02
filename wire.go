package chm

// On-disk magic signatures (compared as raw ASCII so the byte order is
// unambiguous).
const (
	magicITSF = "ITSF"
	magicITSP = "ITSP"
	magicPMGL = "PMGL"
	magicPMGI = "PMGI"
	magicLZXC = "LZXC"
)

// Fixed structure sizes from the ITSF/ITSP specification.
const (
	itsfHeaderSize    = 96
	headerSection0Len = 24
	itspHeaderSize    = 84
	chunkHeaderSize   = 0x14
	nilChunk          = uint32(0xffffffff)
)

// ITSF header field offsets.
const (
	offItsfMagic         = 0x00
	offItsfVersion       = 0x04
	offItsfHeaderLength  = 0x08
	offItsfUnknown1      = 0x0c
	offItsfTimestamp     = 0x10
	offItsfLanguageID    = 0x14
	offItsfGUID          = 0x18 // 16 bytes: {7C01FD10-7BAA-11D0-9E0C-00A0C922E6EC}
	offItsfHS0Offset     = 0x28
	offItsfHS0Length     = 0x30
	offItsfHS1Offset     = 0x38
	offItsfHS1Length     = 0x40
	offItsfContentOffset = 0x48
)

// Header Section 0 field offsets (relative to the section start).
const (
	offHS0FileSize = 0x08
)

// ITSP directory header field offsets (relative to the section start).
const (
	offItspMagic        = 0x00
	offItspVersion      = 0x04
	offItspHeaderLength = 0x08
	offItspUnknown1     = 0x0c
	offItspChunkSize    = 0x10
	offItspDensity      = 0x14
	offItspDepth        = 0x18
	offItspRootChunk    = 0x1c
	offItspFirstPMGL    = 0x20
	offItspLastPMGL     = 0x24
	offItspNumChunks    = 0x2c
	offItspLanguageID   = 0x30
	offItspGUID         = 0x34
)

// Directory chunk (PMGL/PMGI) header field offsets.
const (
	offChunkMagic    = 0x00
	offChunkTailLen  = 0x04 // length of the quickref/free tail area
	offChunkReserved = 0x08
	offChunkPrev     = 0x0c
	offChunkNext     = 0x10
	offChunkEntries  = chunkHeaderSize
)

// LZXC ControlData field offsets (relative to the ControlData stream).
const (
	offLzxcCount         = 0x00
	offLzxcMagic         = 0x04
	offLzxcVersion       = 0x08
	offLzxcResetInterval = 0x0c
	offLzxcWindowSize    = 0x10
	offLzxcCacheSize     = 0x14
	lzxcMinSize          = 0x18
)

// ResetTable field offsets (relative to the ResetTable stream).
const (
	offRTVersion       = 0x00
	offRTBlockCount    = 0x04
	offRTEntrySize     = 0x08
	offRTTableOffset   = 0x0c
	offRTUncompressed  = 0x10
	offRTCompressed    = 0x18
	offRTBlockLen      = 0x20
	rtHeaderSize       = 0x28
	rtEntrySizeDefault = 8
	rtVersionExpected  = 2
)

// Well-known DataSpace stream names.
const (
	pathControlData = "::DataSpace/Storage/MSCompressed/ControlData"
	pathContent     = "::DataSpace/Storage/MSCompressed/Content"
	pathResetTable  = "::DataSpace/Storage/MSCompressed/Transform/{7FC28940-9D31-11D0-9B27-00A0C91E9C7C}/InstanceData/ResetTable"
)

func readU16(b []byte, off int) (uint16, bool) {
	if off < 0 || off+2 > len(b) {
		return 0, false
	}
	return uint16(b[off]) | uint16(b[off+1])<<8, true
}

func readU32(b []byte, off int) (uint32, bool) {
	if off < 0 || off+4 > len(b) {
		return 0, false
	}
	return uint32(b[off]) | uint32(b[off+1])<<8 |
		uint32(b[off+2])<<16 | uint32(b[off+3])<<24, true
}

func readU64(b []byte, off int) (uint64, bool) {
	if off < 0 || off+8 > len(b) {
		return 0, false
	}
	return uint64(b[off]) | uint64(b[off+1])<<8 |
		uint64(b[off+2])<<16 | uint64(b[off+3])<<24 |
		uint64(b[off+4])<<32 | uint64(b[off+5])<<40 |
		uint64(b[off+6])<<48 | uint64(b[off+7])<<56, true
}

func magicAt(b []byte, off int) string {
	if off < 0 || off+4 > len(b) {
		return ""
	}
	return string(b[off : off+4])
}

// rangeWithin reports whether [off, off+length) is fully inside a buffer of
// size total. All arithmetic is uint64 to avoid integer overflow.
func rangeWithin(off, length, total uint64) bool {
	return off <= total && length <= total-off
}

// intervalsOverlap reports whether half-open intervals [a0,a1) and [b0,b1)
// overlap (touching endpoints do not overlap).
func intervalsOverlap(a0, a1, b0, b1 uint64) bool {
	return a0 < b1 && b0 < a1
}

func isPowerOfTwo(v uint32) bool {
	return v != 0 && v&(v-1) == 0
}
