package xarscan

import (
	"encoding/binary"
	"errors"
	"fmt"
)

const (
	// HeaderMagic is the four-byte big-endian magic of every XAR header: "xar!".
	HeaderMagic = "xar!"
	// HeaderSize is the fixed on-disk size of the XAR header in bytes.
	HeaderSize = 28
	// HeaderVersion is the only XAR header version understood by this package.
	HeaderVersion = 1
)

// Checksum algorithm identifiers carried by the header's uint32 field.
// Values 0..3 match the historical XAR enum; 4 is the Apple extension for
// SHA-512 observed in current macOS /usr/bin/xar output.
const (
	AlgNone   uint32 = 0
	AlgSHA1   uint32 = 1
	AlgMD5    uint32 = 2
	AlgSHA256 uint32 = 3
	AlgSHA512 uint32 = 4
)

// Sentinel errors returned by the low-level ParseHeader helper. Scan and
// ScanBytes never use these for malicious content: they turn header problems
// into critical Findings on the Report instead.
var (
	ErrHeaderTooShort = errors.New("xarscan: XAR header is shorter than 28 bytes")
	ErrBadMagic       = errors.New("xarscan: bad XAR magic (want \"xar!\")")
)

// Header is the decoded 28-byte big-endian XAR file header.
type Header struct {
	// Magic is the decoded magic string, always HeaderMagic after a successful parse.
	Magic string
	// HeaderLength is the header length field (uint16), normally HeaderSize.
	HeaderLength uint16
	// Version is the format version field (uint16), normally HeaderVersion.
	Version uint16
	// TOCCompressedSize is the zlib-compressed TOC length in bytes (uint64).
	TOCCompressedSize uint64
	// TOCUncompressedSize is the declared expanded XML TOC length in bytes (uint64).
	TOCUncompressedSize uint64
	// ChecksumAlg is the header checksum algorithm identifier (uint32).
	ChecksumAlg uint32
}

// ParseHeader decodes the 28-byte big-endian header from raw. It requires at
// least HeaderSize bytes and a valid magic. Structural policy checks (header
// length, version) are performed by Scan because they are archive findings
// rather than parse failures.
func ParseHeader(raw []byte) (*Header, error) {
	if len(raw) < HeaderSize {
		return nil, fmt.Errorf("%w: got %d bytes", ErrHeaderTooShort, len(raw))
	}
	if string(raw[0:4]) != HeaderMagic {
		return nil, fmt.Errorf("%w: %q", ErrBadMagic, string(raw[0:4]))
	}
	return decodeHeader(raw), nil
}

// decodeHeader decodes the fields without validating the magic or length.
// The caller guarantees len(raw) >= HeaderSize.
func decodeHeader(raw []byte) *Header {
	return &Header{
		Magic:               string(raw[0:4]),
		HeaderLength:        binary.BigEndian.Uint16(raw[4:6]),
		Version:             binary.BigEndian.Uint16(raw[6:8]),
		TOCCompressedSize:   binary.BigEndian.Uint64(raw[8:16]),
		TOCUncompressedSize: binary.BigEndian.Uint64(raw[16:24]),
		ChecksumAlg:         binary.BigEndian.Uint32(raw[24:28]),
	}
}
