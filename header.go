package recover

import (
	"encoding/binary"
	"hash/crc32"
)

// Physical page and framing constants.
const (
	// PageSize is the fixed size of every physical page in the record stream:
	// 32 KiB. Page boundaries are the only guaranteed resynchronisation points.
	PageSize = 32 << 10

	// HeaderSize is the fixed size of the per-segment delimiter header.
	HeaderSize = 7

	// DefaultMaxRecordBytes is the default hard assembly quota for one logical
	// record and the worst-case resident buffer of a Machine: 128 KiB.
	DefaultMaxRecordBytes = 128 << 10

	// DefaultChecksumMask is XOR-ed with the CRC-32/IEEE of every segment to
	// produce the stored masked checksum code.
	DefaultChecksumMask uint32 = 0x9E3779B9

	// DefaultBlockSize is the block size used by DecodeAll when reading from
	// an io.Reader: 64 KiB.
	DefaultBlockSize = 64 << 10
)

// SegmentType is the segmentation role stored in the last header byte.
type SegmentType uint8

const (
	// SegmentSingle marks a complete logical record carried by one segment.
	SegmentSingle SegmentType = 1
	// SegmentFirst marks the first segment of a multi-segment record.
	SegmentFirst SegmentType = 2
	// SegmentMiddle marks a continuation segment of a multi-segment record.
	SegmentMiddle SegmentType = 3
	// SegmentLast marks the final segment of a multi-segment record.
	SegmentLast SegmentType = 4
)

// Valid reports whether t is one of the defined segment types.
func (t SegmentType) Valid() bool {
	switch t {
	case SegmentSingle, SegmentFirst, SegmentMiddle, SegmentLast:
		return true
	default:
		return false
	}
}

// String returns the stable textual name of the segment type.
func (t SegmentType) String() string {
	switch t {
	case SegmentSingle:
		return "single"
	case SegmentFirst:
		return "first"
	case SegmentMiddle:
		return "middle"
	case SegmentLast:
		return "last"
	default:
		return "unknown(" + string(rune('0'+t)) + ")"
	}
}

// Header is the decoded 7-byte segment delimiter header.
//
// Wire layout (all multi-byte integers big-endian):
//
//	Byte 0..3  Checksum  uint32  masked CRC-32/IEEE (see PutHeader)
//	Byte 4..5  Length    uint16  payload length L in bytes
//	Byte 6     Type      uint8   SegmentType
type Header struct {
	Checksum uint32
	Length   uint16
	Type     SegmentType
}

// ParseHeader decodes a header from a buffer of at least HeaderSize bytes.
func ParseHeader(b []byte) Header {
	return Header{
		Checksum: binary.BigEndian.Uint32(b[0:4]),
		Length:   binary.BigEndian.Uint16(b[4:6]),
		Type:     SegmentType(b[6]),
	}
}

// SegmentChecksum returns the masked checksum for a segment. The unmasked
// value is CRC-32/IEEE over the three header bytes that encode length and
// type (header bytes 4..7) followed by the segment payload.
func SegmentChecksum(mask uint32, typ SegmentType, length uint16, payload []byte) uint32 {
	var meta [3]byte
	binary.BigEndian.PutUint16(meta[0:2], length)
	meta[2] = byte(typ)
	crc := crc32.Update(0, crc32.IEEETable, meta[:])
	crc = crc32.Update(crc, crc32.IEEETable, payload)
	return crc ^ mask
}

// PutHeader encodes h into dst, which must have capacity at least HeaderSize.
// The checksum is computed from h.Length, h.Type and payload; h.Checksum is
// ignored so callers only need to describe length and type.
func PutHeader(dst []byte, h Header, mask uint32, payload []byte) {
	binary.BigEndian.PutUint32(dst[0:4], SegmentChecksum(mask, h.Type, h.Length, payload))
	binary.BigEndian.PutUint16(dst[4:6], h.Length)
	dst[6] = byte(h.Type)
}

// AppendSegment appends one complete framed segment (7-byte header followed
// by payload) to dst and returns the extended slice. It is the canonical
// encoder helper used by StreamWriter and by recovery-host test generators.
//
// Callers must guarantee len(payload) <= MaxFragmentPayload of the matching
// Machine/StreamWriter configuration (default PageSize-HeaderSize).
func AppendSegment(dst []byte, typ SegmentType, payload []byte, mask uint32) []byte {
	var header [HeaderSize]byte
	PutHeader(header[:], Header{Length: uint16(len(payload)), Type: typ}, mask, payload)
	dst = append(dst, header[:]...)
	dst = append(dst, payload...)
	return dst
}
