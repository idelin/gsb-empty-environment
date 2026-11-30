package openpgp

import (
	"encoding/binary"
	"fmt"
	"time"
)

// LiteralData is a parsed Literal Data packet.
type LiteralData struct {
	Format   byte
	Filename string
	Modified time.Time
	Data     []byte
}

// ParseLiteralData decodes exactly one Literal Data packet.
func ParseLiteralData(data []byte) (*LiteralData, error) {
	packets, err := DecodePackets(data)
	if err != nil {
		return nil, err
	}
	if len(packets) != 1 || packets[0].Header.Tag != TagLiteralData {
		return nil, fmt.Errorf("%w: expected exactly one literal-data packet", ErrMalformedPacket)
	}
	return ParseLiteralDataBody(packets[0].Body)
}

// ParseLiteralDataBody parses a Literal Data packet body.
func ParseLiteralDataBody(body []byte) (*LiteralData, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: literal-data body is too short", ErrTruncatedPacket)
	}
	format := body[0]
	if format != 'b' && format != 't' && format != 'u' {
		return nil, fmt.Errorf("%w: literal-data format %#x", ErrMalformedPacket, format)
	}

	filenameLen := int(body[1])
	if filenameLen > len(body)-6 {
		return nil, fmt.Errorf("%w: literal filename overruns packet body", ErrTruncatedPacket)
	}
	pos := 2
	filename := string(body[pos : pos+filenameLen])
	pos += filenameLen
	if len(body)-pos < 4 {
		return nil, fmt.Errorf("%w: missing literal modification time", ErrTruncatedPacket)
	}
	modified := time.Unix(int64(binary.BigEndian.Uint32(body[pos:pos+4])), 0).UTC()
	pos += 4

	return &LiteralData{
		Format:   format,
		Filename: filename,
		Modified: modified,
		Data:     cloneBytes(body[pos:]),
	}, nil
}
