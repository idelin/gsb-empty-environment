package wal

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// On-disk constants from the official SQLite WAL file format.
const (
	HeaderSize    = 32 // size of a WAL header
	FrameHdrSize  = 24 // size of a frame header
	ReadMarkCount = 5  // number of shared read-mark slots aReadMark[0..4]

	// WALMagicLE selects little-endian word order for checksums.
	WALMagicLE uint32 = 0x377f0682
	// WALMagicBE selects big-endian word order for checksums.
	WALMagicBE uint32 = 0x377f0683

	// WALHeaderVersion is the fixed WAL format version (magic field 2).
	WALHeaderVersion uint32 = 3007000
)

var (
	// ErrBadHeader is returned when a WAL header is truncated, has an unknown
	// magic/version or a broken header checksum.
	ErrBadHeader = errors.New("wal: invalid WAL header")
	// ErrBadPageSize is returned for a page size that is not a power of two
	// in [512, 65536].
	ErrBadPageSize = errors.New("wal: invalid page size")
)

// Header models the 32-byte big-endian WAL header.
//
// Layout (all multi-byte integers are big-endian on disk):
//
//	offset 0  magic; 0x377f0682 (LE checksum) or 0x377f0683 (BE checksum)
//	offset 4  file format version (3007000)
//	offset 8  page size
//	offset 12 checkpoint sequence number
//	offset 16 salt-1 (incremented on every WAL restart)
//	offset 20 salt-2 (randomized on every WAL restart)
//	offset 24 checksum-1 over the first 24 header bytes
//	offset 28 checksum-2 over the first 24 header bytes
type Header struct {
	Magic         uint32
	Version       uint32
	PageSize      uint32
	CheckpointSeq uint32
	Salt1         uint32
	Salt2         uint32
	Checksum1     uint32
	Checksum2     uint32
}

// FrameHeader models the 24-byte big-endian frame header.
//
// Layout:
//
//	offset 0  page number
//	offset 4  database size in pages after commit (0 within a transaction)
//	offset 8  salt-1, copied from the WAL header
//	offset 12 salt-2, copied from the WAL header
//	offset 16 cumulative checksum-1
//	offset 20 cumulative checksum-2
//
// Only the first 8 bytes (pgno, dbSize) participate in the frame checksum,
// together with the full page payload.
type FrameHeader struct {
	PageNo    uint32
	DBSize    uint32
	Salt1     uint32
	Salt2     uint32
	Checksum1 uint32
	Checksum2 uint32
}

// littleChecksum reports whether the magic selects little-endian word order.
func littleChecksum(magic uint32) bool {
	switch magic {
	case WALMagicLE:
		return true
	case WALMagicBE:
		return false
	default:
		panic(fmt.Sprintf("wal: unknown WAL magic 0x%08x", magic))
	}
}

// validPageSize reports whether n is a supported WAL page size.
func validPageSize(n uint32) bool {
	if n < 512 || n > 65536 {
		return false
	}
	return n&(n-1) == 0
}

// checksum implements the SQLite walChecksumBytes algorithm: a cumulative,
// word-wise additive 64-bit checksum carried as the pair (s0, s1).
//
// data must be a multiple of 8 bytes; it is consumed as successive 32-bit
// words in the byte order selected by little. Each pair of words updates:
//
//	s0 += word0 + s1
//	s1 += word1 + s0
//
// All arithmetic is unsigned 32-bit and naturally wraps on overflow.
func checksum(little bool, data []byte, s0, s1 uint32) (uint32, uint32) {
	if len(data)%8 != 0 {
		panic(fmt.Sprintf("wal: checksum input length %d is not a multiple of 8", len(data)))
	}
	var order binary.ByteOrder = binary.BigEndian
	if little {
		order = binary.LittleEndian
	}
	for i := 0; i < len(data); i += 8 {
		w0 := order.Uint32(data[i:])
		w1 := order.Uint32(data[i+4:])
		s0 += w0 + s1
		s1 += w1 + s0
	}
	return s0, s1
}

// MarshalBinary encodes the header into exactly 32 big-endian bytes. The
// stored checksum fields are not recomputed; callers use ChecksumHeader.
func (h *Header) MarshalBinary() ([]byte, error) {
	buf := make([]byte, HeaderSize)
	binary.BigEndian.PutUint32(buf[0:], h.Magic)
	binary.BigEndian.PutUint32(buf[4:], h.Version)
	binary.BigEndian.PutUint32(buf[8:], h.PageSize)
	binary.BigEndian.PutUint32(buf[12:], h.CheckpointSeq)
	binary.BigEndian.PutUint32(buf[16:], h.Salt1)
	binary.BigEndian.PutUint32(buf[20:], h.Salt2)
	binary.BigEndian.PutUint32(buf[24:], h.Checksum1)
	binary.BigEndian.PutUint32(buf[28:], h.Checksum2)
	return buf, nil
}

// UnmarshalBinary decodes a 32-byte big-endian WAL header.
func (h *Header) UnmarshalBinary(data []byte) error {
	if len(data) < HeaderSize {
		return fmt.Errorf("%w: need %d bytes, got %d", ErrBadHeader, HeaderSize, len(data))
	}
	h.Magic = binary.BigEndian.Uint32(data[0:])
	h.Version = binary.BigEndian.Uint32(data[4:])
	h.PageSize = binary.BigEndian.Uint32(data[8:])
	h.CheckpointSeq = binary.BigEndian.Uint32(data[12:])
	h.Salt1 = binary.BigEndian.Uint32(data[16:])
	h.Salt2 = binary.BigEndian.Uint32(data[20:])
	h.Checksum1 = binary.BigEndian.Uint32(data[24:])
	h.Checksum2 = binary.BigEndian.Uint32(data[28:])
	if h.Magic != WALMagicLE && h.Magic != WALMagicBE {
		return fmt.Errorf("%w: unknown magic 0x%08x", ErrBadHeader, h.Magic)
	}
	if h.Version != WALHeaderVersion {
		return fmt.Errorf("%w: unsupported version %d", ErrBadHeader, h.Version)
	}
	if !validPageSize(h.PageSize) {
		return fmt.Errorf("%w: page size %d", ErrBadPageSize, h.PageSize)
	}
	return nil
}

// ChecksumHeader computes the header checksum over the first 24 bytes of the
// encoded header, starting from (0, 0).
func ChecksumHeader(h *Header) (uint32, uint32) {
	buf := make([]byte, HeaderSize)
	binary.BigEndian.PutUint32(buf[0:], h.Magic)
	binary.BigEndian.PutUint32(buf[4:], h.Version)
	binary.BigEndian.PutUint32(buf[8:], h.PageSize)
	binary.BigEndian.PutUint32(buf[12:], h.CheckpointSeq)
	binary.BigEndian.PutUint32(buf[16:], h.Salt1)
	binary.BigEndian.PutUint32(buf[20:], h.Salt2)
	return checksum(littleChecksum(h.Magic), buf[:24], 0, 0)
}

// MarshalBinary encodes the frame header into exactly 24 big-endian bytes.
func (f *FrameHeader) MarshalBinary() ([]byte, error) {
	buf := make([]byte, FrameHdrSize)
	binary.BigEndian.PutUint32(buf[0:], f.PageNo)
	binary.BigEndian.PutUint32(buf[4:], f.DBSize)
	binary.BigEndian.PutUint32(buf[8:], f.Salt1)
	binary.BigEndian.PutUint32(buf[12:], f.Salt2)
	binary.BigEndian.PutUint32(buf[16:], f.Checksum1)
	binary.BigEndian.PutUint32(buf[20:], f.Checksum2)
	return buf, nil
}

// UnmarshalBinary decodes a 24-byte big-endian frame header.
func (f *FrameHeader) UnmarshalBinary(data []byte) error {
	if len(data) < FrameHdrSize {
		return fmt.Errorf("wal: short frame header: need %d bytes, got %d", FrameHdrSize, len(data))
	}
	f.PageNo = binary.BigEndian.Uint32(data[0:])
	f.DBSize = binary.BigEndian.Uint32(data[4:])
	f.Salt1 = binary.BigEndian.Uint32(data[8:])
	f.Salt2 = binary.BigEndian.Uint32(data[12:])
	f.Checksum1 = binary.BigEndian.Uint32(data[16:])
	f.Checksum2 = binary.BigEndian.Uint32(data[20:])
	return nil
}

// frameChecksum computes the cumulative checksum of a frame. It covers the
// first 8 bytes of the frame header (pgno, dbSize) and the complete page,
// continuing from the previous frame's (s0, s1).
func frameChecksum(little bool, hdr *FrameHeader, page []byte, s0, s1 uint32) (uint32, uint32) {
	head := make([]byte, FrameHdrSize)
	binary.BigEndian.PutUint32(head[0:], hdr.PageNo)
	binary.BigEndian.PutUint32(head[4:], hdr.DBSize)
	s0, s1 = checksum(little, head[:8], s0, s1)
	return checksum(little, page, s0, s1)
}
