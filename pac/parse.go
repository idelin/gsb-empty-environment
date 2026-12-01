package pac

import (
	"encoding/binary"
	"fmt"
	"sort"
)

// InfoBuffer is one validated PAC_INFO_BUFFER directory entry and the slice of
// the raw PAC bytes it describes. Data aliases PAC.Raw; it must not be
// modified in place (verification works on a cloned PAC when zeroing tags).
type InfoBuffer struct {
	// Type is the PAC_INFO_BUFFER ulType (see Type* constants).
	Type uint32
	// Size is ulBufferSize, the exact payload length in bytes.
	Size uint32
	// Offset is the ULONG64 offset from the start of the PACTYPE.
	Offset uint64
	// Index is the directory entry position (0-based).
	Index int
	// Data is raw[Offset : Offset+Size].
	Data []byte
}

// AbsStart returns the absolute start offset inside PAC.Raw.
func (b InfoBuffer) AbsStart() int { return int(b.Offset) }

// AbsEnd returns the absolute end offset (exclusive) inside PAC.Raw.
func (b InfoBuffer) AbsEnd() int { return int(b.Offset) + int(b.Size) }

// PAC is a parsed and structurally validated PACTYPE blob.
type PAC struct {
	// Raw is the original PAC binary buffer supplied to Parse.
	Raw []byte
	// Version is the PACTYPE Version field (validated to be 0).
	Version uint32
	// Count is cBuffers.
	Count uint32
	// Buffers are the directory entries in directory order.
	Buffers []InfoBuffer

	byType map[uint32]*InfoBuffer
}

// Buffer returns the first directory entry of the given type. Duplicate
// critical types are rejected by Parse, so for the extracted types the
// returned pointer is unambiguous.
func (p *PAC) Buffer(bufferType uint32) (*InfoBuffer, bool) {
	if p == nil {
		return nil, false
	}
	b, ok := p.byType[bufferType]
	return b, ok
}

// MustBuffer returns the buffer of the given type or nil when absent.
func (p *PAC) MustBuffer(bufferType uint32) *InfoBuffer {
	b, _ := p.Buffer(bufferType)
	return b
}

// criticalBufferTypes are the buffer kinds the security gate extracts; a
// duplicated one is always a smuggling/confusion attempt.
var criticalBufferTypes = map[uint32]struct{}{
	TypeLogonInfo:       {},
	TypeServerChecksum:  {},
	TypePrivSvrChecksum: {},
	TypeClientInfo:      {},
	TypeAttributesInfo:  {},
	TypeRequestorSID:    {},
}

type bufferExtent struct {
	start int
	end   int
	typ   uint32
	index int
}

// Parse decodes a raw PACTYPE buffer and enforces the structural safety rules
// required before any cryptographic or identity decision:
//
//   - PACTYPE header is present and Version == 0;
//   - the whole PAC_INFO_BUFFER directory fits inside the buffer;
//   - every Offset is 8-byte aligned and points at/after the directory;
//   - every [Offset, Offset+Size) extent is inside the raw buffer;
//   - buffer extents are pairwise non-overlapping;
//   - critical buffer types occur at most once.
func Parse(raw []byte) (*PAC, error) {
	if len(raw) < pactypeHeader {
		return nil, fmt.Errorf("%w: PACTYPE header needs %d bytes, got %d",
			ErrTruncated, pactypeHeader, len(raw))
	}

	count := binary.LittleEndian.Uint32(raw[0:4])
	version := binary.LittleEndian.Uint32(raw[4:8])
	if version != pactypeVersion0 {
		return nil, fmt.Errorf("%w: got Version=%d", ErrBadVersion, version)
	}

	// Directory occupies [8, 8+16*cBuffers). Use uint64 for the product.
	directoryEnd64 := uint64(pactypeHeader) + uint64(count)*infoBufferSize
	if directoryEnd64 > uint64(len(raw)) {
		return nil, fmt.Errorf("%w: cBuffers=%d directory ends at %d but PAC is %d bytes",
			ErrTruncated, count, directoryEnd64, len(raw))
	}

	pac := &PAC{
		Raw:     raw,
		Version: version,
		Count:   count,
		byType:  make(map[uint32]*InfoBuffer),
	}

	extents := make([]bufferExtent, 0, count)
	firstCritical := make(map[uint32]int)

	for i := uint32(0); i < count; i++ {
		entryOff := pactypeHeader + int(i)*infoBufferSize
		bufferType := binary.LittleEndian.Uint32(raw[entryOff : entryOff+4])
		size := binary.LittleEndian.Uint32(raw[entryOff+4 : entryOff+8])
		offset64 := binary.LittleEndian.Uint64(raw[entryOff+8 : entryOff+16])

		if offset64&7 != 0 {
			return nil, fmt.Errorf("%w: entry %d type=%d Offset=%d",
				ErrBadAlignment, i, bufferType, offset64)
		}
		extentEnd64 := offset64 + uint64(size)
		if extentEnd64 < offset64 {
			return nil, fmt.Errorf("%w: entry %d type=%d Offset+Size overflows",
				ErrBufferOutOfRange, i, bufferType)
		}
		if offset64 < directoryEnd64 {
			return nil, fmt.Errorf("%w: entry %d type=%d Offset=%d lies inside the header/directory ending at %d",
				ErrBufferOutOfRange, i, bufferType, offset64, directoryEnd64)
		}
		if extentEnd64 > uint64(len(raw)) {
			return nil, fmt.Errorf("%w: entry %d type=%d extent [%d,%d) exceeds PAC length %d",
				ErrBufferOutOfRange, i, bufferType, offset64, extentEnd64, len(raw))
		}
		start := int(offset64)
		end := int(extentEnd64)

		if _, critical := criticalBufferTypes[bufferType]; critical {
			if prev, dup := firstCritical[bufferType]; dup {
				return nil, fmt.Errorf("%w: type %d appears at directory entries %d and %d",
					ErrDuplicateBuffer, bufferType, prev, i)
			}
			firstCritical[bufferType] = int(i)
		}

		buffer := InfoBuffer{
			Type:   bufferType,
			Size:   size,
			Offset: offset64,
			Index:  int(i),
			Data:   raw[start:end],
		}
		pac.Buffers = append(pac.Buffers, buffer)
		extents = append(extents, bufferExtent{
			start: start, end: end, typ: bufferType, index: int(i),
		})
	}

	// Pairwise overlap check: sorting by start turns overlap into an adjacent
	// sweep. Identical starts are caught because a non-empty previous extent
	// ends strictly after its start.
	sorted := append([]bufferExtent(nil), extents...)
	sort.Slice(sorted, func(i, j int) bool {
		if sorted[i].start != sorted[j].start {
			return sorted[i].start < sorted[j].start
		}
		return sorted[i].end < sorted[j].end
	})
	for i := 1; i < len(sorted); i++ {
		prev := sorted[i-1]
		cur := sorted[i]
		if cur.start < prev.end {
			return nil, fmt.Errorf("%w: type=%d entry %d range [%d,%d) intersects type=%d entry %d range [%d,%d)",
				ErrBufferOverlap, prev.typ, prev.index, prev.start, prev.end,
				cur.typ, cur.index, cur.start, cur.end)
		}
	}

	for i := range pac.Buffers {
		b := &pac.Buffers[i]
		if _, exists := pac.byType[b.Type]; !exists {
			pac.byType[b.Type] = b
		}
	}
	return pac, nil
}

// zeroSignatureField clears the PAC_SIGNATURE_DATA Signature bytes of the given
// checksum buffer in the caller-owned copy pacCopy. The 4-byte SignatureType is
// preserved; only the tag after it is zeroed, as required by MS-PAC server
// signature verification.
func zeroSignatureField(pacCopy []byte, buffer *InfoBuffer) {
	sigStart := buffer.AbsStart() + 4
	sigEnd := buffer.AbsEnd()
	if sigStart < 0 || sigEnd > len(pacCopy) || sigStart > sigEnd {
		// Parse validated the extent; this is defensive.
		return
	}
	for i := sigStart; i < sigEnd; i++ {
		pacCopy[i] = 0
	}
}
