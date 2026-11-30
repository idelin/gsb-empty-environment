package openpgp

import (
	"encoding/binary"
	"fmt"
)

// PacketTag is the OpenPGP packet type octet. New-format packets use all six
// low bits; old-format packets can represent only tags 0 through 15.
type PacketTag uint8

const (
	TagReserved                       PacketTag = 0
	TagPublicKeyEncryptedSession      PacketTag = 1
	TagSignature                      PacketTag = 2
	TagSymmetricKeyEncryptedSession   PacketTag = 3
	TagOnePassSignature               PacketTag = 4
	TagSecretKey                      PacketTag = 5
	TagPublicKey                      PacketTag = 6
	TagSecretSubkey                   PacketTag = 7
	TagCompressedData                 PacketTag = 8
	TagSymmetricEncryptedData         PacketTag = 9
	TagMarker                         PacketTag = 10
	TagLiteralData                    PacketTag = 11
	TagTrust                          PacketTag = 12
	TagUserID                         PacketTag = 13
	TagPublicSubkey                   PacketTag = 14
	TagUserAttribute                  PacketTag = 17
	TagSymEncryptedIntegrityProtected PacketTag = 18
	TagModificationDetectionCode      PacketTag = 19
	TagAEADEncryptedData              PacketTag = 20
)

// HeaderFormat identifies the OpenPGP packet header encoding.
type HeaderFormat uint8

const (
	OldPacketHeader HeaderFormat = iota
	NewPacketHeader
)

// PacketHeader describes a packet's framing. Length is the reconstructed body
// length. Partial is true when the body used at least one new-format partial
// length chunk.
type PacketHeader struct {
	Format  HeaderFormat
	Tag     PacketTag
	Length  int
	Partial bool
}

// Packet is a fully consumed, bounded OpenPGP packet. Body contains only the
// packet body, while Raw contains the header and body exactly as decoded.
type Packet struct {
	Header PacketHeader
	Body   []byte
	Raw    []byte
}

// DecodePackets strictly decodes a complete sequence of OpenPGP packets.
//
// Old-format 1-, 2-, and 4-octet lengths and new-format 1-, 2-, and 5-octet
// lengths are supported. New-format partial body lengths are concatenated into
// one bounded packet body. Old-format indeterminate lengths are rejected: they
// make packet boundaries and nested payloads ambiguous.
func DecodePackets(data []byte) ([]Packet, error) {
	var packets []Packet
	for offset := 0; offset < len(data); {
		p, next, err := decodePacket(data, offset)
		if err != nil {
			return nil, fmt.Errorf("packet at offset %d: %w", offset, err)
		}
		if next <= offset {
			return nil, fmt.Errorf("%w: packet decoder made no progress", ErrMalformedPacket)
		}
		packets = append(packets, p)
		offset = next
	}
	return packets, nil
}

func decodePacket(data []byte, offset int) (Packet, int, error) {
	if offset < 0 || offset >= len(data) {
		return Packet{}, offset, fmt.Errorf("%w: missing packet header", ErrTruncatedPacket)
	}

	start := offset
	first := data[offset]
	offset++

	header := PacketHeader{}
	if first&0x80 == 0 {
		return Packet{}, start, fmt.Errorf("%w: packet tag octet %#x is not a packet header", ErrMalformedPacket, first)
	}

	var bodyLen int
	var partial bool

	if first&0x40 == 0 {
		header.Format = OldPacketHeader
		header.Tag = PacketTag((first >> 2) & 0x0f)
		if header.Tag == TagReserved {
			return Packet{}, start, fmt.Errorf("%w: reserved packet tag", ErrMalformedPacket)
		}

		lengthType := first & 0x03
		switch lengthType {
		case 0:
			if offset >= len(data) {
				return Packet{}, start, fmt.Errorf("%w: missing one-octet body length", ErrTruncatedPacket)
			}
			bodyLen = int(data[offset])
			offset++
		case 1:
			if len(data)-offset < 2 {
				return Packet{}, start, fmt.Errorf("%w: missing two-octet body length", ErrTruncatedPacket)
			}
			bodyLen = int(binary.BigEndian.Uint16(data[offset : offset+2]))
			offset += 2
		case 2:
			if len(data)-offset < 4 {
				return Packet{}, start, fmt.Errorf("%w: missing four-octet body length", ErrTruncatedPacket)
			}
			length, err := uint32Length(binary.BigEndian.Uint32(data[offset : offset+4]))
			if err != nil {
				return Packet{}, start, err
			}
			bodyLen = length
			offset += 4
		case 3:
			return Packet{}, start, fmt.Errorf("%w: old-format indeterminate body length", ErrMalformedPacket)
		}

		if bodyLen > len(data)-offset {
			return Packet{}, start, fmt.Errorf("%w: body length %d exceeds %d available bytes", ErrTruncatedPacket, bodyLen, len(data)-offset)
		}
		body := cloneBytes(data[offset : offset+bodyLen])
		offset += bodyLen
		header.Length = bodyLen
		return Packet{Header: header, Body: body, Raw: cloneBytes(data[start:offset])}, offset, nil
	}

	header.Format = NewPacketHeader
	header.Tag = PacketTag(first & 0x3f)
	if header.Tag == TagReserved {
		return Packet{}, start, fmt.Errorf("%w: reserved packet tag", ErrMalformedPacket)
	}
	var body []byte
	for {
		n, isPartial, err := readNewLength(data, &offset)
		if err != nil {
			return Packet{}, start, err
		}
		if isPartial {
			partial = true
			if n == 0 {
				return Packet{}, start, fmt.Errorf("%w: zero partial body length", ErrMalformedPacket)
			}
		}
		if n > len(data)-offset {
			return Packet{}, start, fmt.Errorf("%w: body chunk length %d exceeds %d available bytes", ErrTruncatedPacket, n, len(data)-offset)
		}
		if len(body) > int(^uint(0)>>1)-n {
			return Packet{}, start, fmt.Errorf("%w: packet body size overflow", ErrMalformedPacket)
		}
		body = append(body, data[offset:offset+n]...)
		offset += n
		if !isPartial {
			break
		}
	}
	header.Length = len(body)
	header.Partial = partial
	return Packet{Header: header, Body: body, Raw: cloneBytes(data[start:offset])}, offset, nil
}

func readNewLength(data []byte, offset *int) (int, bool, error) {
	if *offset >= len(data) {
		return 0, false, fmt.Errorf("%w: missing new-format body length", ErrTruncatedPacket)
	}
	first := data[*offset]
	(*offset)++

	switch {
	case first < 192:
		return int(first), false, nil
	case first < 224:
		if *offset >= len(data) {
			return 0, false, fmt.Errorf("%w: missing second length octet", ErrTruncatedPacket)
		}
		second := int(data[*offset])
		(*offset)++
		return (int(first)-192)<<8 + second + 192, false, nil
	case first < 255:
		return 1 << (first & 0x1f), true, nil
	default:
		if len(data)-*offset < 4 {
			return 0, false, fmt.Errorf("%w: missing four-octet extension length", ErrTruncatedPacket)
		}
		length, err := uint32Length(binary.BigEndian.Uint32(data[*offset : *offset+4]))
		if err != nil {
			return 0, false, err
		}
		*offset += 4
		return length, false, nil
	}
}

func uint32Length(n uint32) (int, error) {
	const maxInt = int(^uint(0) >> 1)
	if uint64(n) > uint64(maxInt) {
		return 0, fmt.Errorf("%w: length %d exceeds platform address space", ErrMalformedPacket, n)
	}
	return int(n), nil
}

func cloneBytes(b []byte) []byte {
	return append([]byte(nil), b...)
}
