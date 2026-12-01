package pac_test

import (
	"encoding/binary"
	"errors"
	"testing"

	"formal.local/w02-ac3c5e0d6f/pac"
)

// writeDirectoryEntry writes a 16-byte PAC_INFO_BUFFER at directory index i.
func writeDirectoryEntry(raw []byte, index int, bufferType, size uint32, offset uint64) {
	off := 8 + 16*index
	binary.LittleEndian.PutUint32(raw[off:off+4], bufferType)
	binary.LittleEndian.PutUint32(raw[off+4:off+8], size)
	binary.LittleEndian.PutUint64(raw[off+8:off+16], offset)
}

func makeHeader(count uint32, version uint32) []byte {
	raw := make([]byte, 8+16*count)
	binary.LittleEndian.PutUint32(raw[0:4], count)
	binary.LittleEndian.PutUint32(raw[4:8], version)
	return raw
}

func TestParse_TruncatedAndVersion(t *testing.T) {
	if _, err := pac.Parse([]byte{1, 0, 0, 0}); !errors.Is(err, pac.ErrTruncated) {
		t.Fatalf("short PAC error = %v, want ErrTruncated", err)
	}
	badVersion := makeHeader(0, 1)
	if _, err := pac.Parse(badVersion); !errors.Is(err, pac.ErrBadVersion) {
		t.Fatalf("bad version error = %v, want ErrBadVersion", err)
	}
	// Directory claims more entries than the buffer holds.
	dirTooBig := makeHeader(3, 0) // only the 48-byte directory itself...
	_ = dirTooBig
	claimed := make([]byte, 8+16*1)
	binary.LittleEndian.PutUint32(claimed[0:4], 5) // cBuffers=5 but room for 1
	if _, err := pac.Parse(claimed); !errors.Is(err, pac.ErrTruncated) {
		t.Fatalf("directory overflow error = %v, want ErrTruncated", err)
	}
}

func TestParse_AlignmentAndBounds(t *testing.T) {
	// Offset not 8-byte aligned.
	raw := makeHeader(1, 0)
	raw = append(raw, make([]byte, 64)...)
	writeDirectoryEntry(raw, 0, pac.TypeClientInfo, 10, 8+16+2) // 26, misaligned
	if _, err := pac.Parse(raw); !errors.Is(err, pac.ErrBadAlignment) {
		t.Fatalf("misaligned error = %v, want ErrBadAlignment", err)
	}

	// Extent beyond end of buffer.
	raw2 := makeHeader(1, 0)
	raw2 = append(raw2, make([]byte, 32)...)
	writeDirectoryEntry(raw2, 0, pac.TypeClientInfo, 100, uint64(8+16)) // [24,124) > 56
	if _, err := pac.Parse(raw2); !errors.Is(err, pac.ErrBufferOutOfRange) {
		t.Fatalf("out-of-range error = %v, want ErrBufferOutOfRange", err)
	}

	// Offset pointing inside the directory/header.
	raw3 := makeHeader(1, 0)
	raw3 = append(raw3, make([]byte, 32)...)
	writeDirectoryEntry(raw3, 0, pac.TypeClientInfo, 8, 8) // offset 8 < directoryEnd 24
	if _, err := pac.Parse(raw3); !errors.Is(err, pac.ErrBufferOutOfRange) {
		t.Fatalf("offset-in-directory error = %v, want ErrBufferOutOfRange", err)
	}
}

// TestParse_OverlappingBuffersSmuggling crafts two directory entries whose
// extents overlap: a large LOGON_INFO buffer swallows a CLIENT_INFO buffer.
// A parser that trusts directory offsets without overlap checks would let one
// buffer's bytes be interpreted as another (buffer smuggling).
func TestParse_OverlappingBuffersSmuggling(t *testing.T) {
	raw := makeHeader(2, 0) // directory ends at 40
	raw = append(raw, make([]byte, 128)...)

	// Entry 0: LOGON_INFO at 40, size 96 -> [40,136) (raw is 168 bytes).
	writeDirectoryEntry(raw, 0, pac.TypeLogonInfo, 96, 40)
	// Entry 1: CLIENT_INFO at 48 (inside entry 0), size 16 -> [48,64).
	writeDirectoryEntry(raw, 1, pac.TypeClientInfo, 16, 48)

	_, err := pac.Parse(raw)
	if !errors.Is(err, pac.ErrBufferOverlap) {
		t.Fatalf("overlap error = %v, want ErrBufferOverlap", err)
	}
}

// TestParse_DuplicateCriticalBuffer rejects two LOGON_INFO directory entries.
func TestParse_DuplicateCriticalBuffer(t *testing.T) {
	raw := makeHeader(2, 0)
	raw = append(raw, make([]byte, 128)...)
	writeDirectoryEntry(raw, 0, pac.TypeLogonInfo, 24, 40) // [40,64)
	writeDirectoryEntry(raw, 1, pac.TypeLogonInfo, 24, 64) // [64,88) adjacent, no overlap
	_, err := pac.Parse(raw)
	if !errors.Is(err, pac.ErrDuplicateBuffer) {
		t.Fatalf("duplicate error = %v, want ErrDuplicateBuffer", err)
	}
}

// TestParse_AdjacentNonOverlappingBuffersAccepted verifies that 8-aligned
// adjacent extents with padding parse and expose Data slices.
func TestParse_AdjacentBuffersAccepted(t *testing.T) {
	raw := makeHeader(2, 0)
	raw = append(raw, make([]byte, 96)...)                    // total 136
	writeDirectoryEntry(raw, 0, pac.TypeClientInfo, 10, 40)   // [40,50)
	writeDirectoryEntry(raw, 1, pac.TypeRequestorSID, 24, 56) // 8-aligned start, [56,80)
	parsed, err := pac.Parse(raw)
	if err != nil {
		t.Fatalf("Parse: %v", err)
	}
	if parsed.Count != 2 || len(parsed.Buffers) != 2 {
		t.Fatalf("count = %d buffers = %d", parsed.Count, len(parsed.Buffers))
	}
	client, ok := parsed.Buffer(pac.TypeClientInfo)
	if !ok || len(client.Data) != 10 {
		t.Fatalf("client buffer not exposed correctly: ok=%v", ok)
	}
	req, ok := parsed.Buffer(pac.TypeRequestorSID)
	if !ok || len(req.Data) != 24 {
		t.Fatalf("requestor buffer not exposed correctly: ok=%v", ok)
	}
}
