// Package rsocket implements the binary RSocket protocol frame codec, MTU
// based fragmentation/reassembly, per stream Request-N credit accounting and
// Lease based admission control using only the Go standard library.
package rsocket

import (
	"encoding/binary"
	"fmt"
)

// FrameType identifies an RSocket frame type.
type FrameType uint8

// Frame type codes as defined by the RSocket protocol.
const (
	TypeReserved        FrameType = 0x00
	TypeSetup           FrameType = 0x01
	TypeLease           FrameType = 0x02
	TypeKeepalive       FrameType = 0x03
	TypeRequestResponse FrameType = 0x04
	TypeRequestStream   FrameType = 0x05
	TypeRequestChannel  FrameType = 0x06
	TypeRequestN        FrameType = 0x07
	TypeCancel          FrameType = 0x08
	TypePayload         FrameType = 0x09
	TypeError           FrameType = 0x0A
	TypeMetadataPush    FrameType = 0x0C
	TypeResume          FrameType = 0x0D
	TypeResumeOK        FrameType = 0x0E
)

// Frame flag bits in the 10 bit header flag field. Values are shared between
// frame types where the RSocket specification reuses the same bit.
const (
	FlagIgnore         uint16 = 0x200
	FlagMetadata       uint16 = 0x100
	FlagResume         uint16 = 0x080
	FlagLease          uint16 = 0x040
	FlagFollows        uint16 = 0x080
	FlagRespond        uint16 = 0x080
	FlagComplete       uint16 = 0x040
	FlagInitial        uint16 = 0x020
	FlagRequestN       uint16 = 0x010
	FlagHeaderComplete uint16 = 0x008
)

const (
	headerSize      = 6
	maxStreamID     = uint32(0x7FFFFFFF)
	maxMetadataLen  = 1 << 24
	defaultMaxFrame = 16 << 20
)

// Frame is implemented by every concrete RSocket frame type in this package.
type Frame interface {
	frameType() FrameType
	flags() uint16
	streamID() uint32
	encode(dst []byte) []byte
}

// Header is the fixed 6 byte RSocket frame header.
type Header struct {
	StreamID uint32
	Type     FrameType
	Flags    uint16
}

// HasMetadata reports whether the METADATA flag is set.
func (h Header) HasMetadata() bool { return h.Flags&FlagMetadata != 0 }

// HasFollows reports whether the FOLLOWS flag is set.
func (h Header) HasFollows() bool { return h.Flags&FlagFollows != 0 }

func (h Header) encode(dst []byte) []byte {
	dst = binary.BigEndian.AppendUint32(dst, h.StreamID&maxStreamID)
	return binary.BigEndian.AppendUint16(dst, uint16(h.Type)<<10|(h.Flags&0x3FF))
}

func decodeHeader(buf []byte) (Header, error) {
	if len(buf) < headerSize {
		return Header{}, ErrShortFrame
	}
	sid := binary.BigEndian.Uint32(buf[0:4])
	if sid&0x80000000 != 0 {
		return Header{}, ErrReservedBitSet
	}
	tf := binary.BigEndian.Uint16(buf[4:6])
	return Header{
		StreamID: sid & maxStreamID,
		Type:     FrameType(tf >> 10),
		Flags:    tf & 0x3FF,
	}, nil
}

// DecodeFrame decodes one complete RSocket frame. The buffer must contain one
// frame beginning at index zero.
func DecodeFrame(buf []byte) (Frame, Header, error) {
	h, err := decodeHeader(buf)
	if err != nil {
		return nil, h, err
	}
	c := &cursor{buf: buf[headerSize:]}
	switch h.Type {
	case TypeSetup:
		return decodeSetup(h, c)
	case TypeLease:
		return decodeLease(h, c)
	case TypeKeepalive:
		return decodeKeepalive(h, c)
	case TypeRequestResponse:
		return decodeRequestResponse(h, c)
	case TypeRequestStream:
		return decodeRequestStream(h, c)
	case TypeRequestChannel:
		return decodeRequestChannel(h, c)
	case TypeRequestN:
		return decodeRequestN(h, c)
	case TypeCancel:
		if h.StreamID == 0 {
			return nil, h, ErrZeroStreamID
		}
		return &CancelFrame{StreamID: h.StreamID}, h, c.remain()
	case TypePayload:
		return decodePayload(h, c)
	case TypeError:
		return decodeError(h, c)
	default:
		return nil, h, fmt.Errorf("%w: type=%d", ErrUnknownFrameType, h.Type)
	}
}

// EncodeFrame serializes a frame into a freshly allocated byte slice.
func EncodeFrame(f Frame) ([]byte, error) {
	out := make([]byte, 0, 64)
	out = f.encode(out)
	if len(out) > defaultMaxFrame {
		return nil, fmt.Errorf("rsocket: encoded frame size %d exceeds limit %d", len(out), defaultMaxFrame)
	}
	return out, nil
}

func payloadFlag(metadata []byte) uint16 {
	if len(metadata) > 0 {
		return FlagMetadata
	}
	return 0
}

// cursor is a bounds checked reader over a frame body.
type cursor struct {
	buf []byte
	pos int
}

func (c *cursor) need(n int) error {
	if c.pos+n > len(c.buf) {
		return ErrShortFrame
	}
	return nil
}

func (c *cursor) u8() (byte, error) {
	if err := c.need(1); err != nil {
		return 0, err
	}
	v := c.buf[c.pos]
	c.pos++
	return v, nil
}

func (c *cursor) u16() (uint16, error) {
	if err := c.need(2); err != nil {
		return 0, err
	}
	v := binary.BigEndian.Uint16(c.buf[c.pos:])
	c.pos += 2
	return v, nil
}

func (c *cursor) u32() (uint32, error) {
	if err := c.need(4); err != nil {
		return 0, err
	}
	v := binary.BigEndian.Uint32(c.buf[c.pos:])
	c.pos += 4
	return v, nil
}

func (c *cursor) u64() (uint64, error) {
	if err := c.need(8); err != nil {
		return 0, err
	}
	v := binary.BigEndian.Uint64(c.buf[c.pos:])
	c.pos += 8
	return v, nil
}

func (c *cursor) mime() (string, error) {
	n, err := c.u8()
	if err != nil {
		return "", err
	}
	if err := c.need(int(n)); err != nil {
		return "", err
	}
	s := string(c.buf[c.pos : c.pos+int(n)])
	c.pos += int(n)
	return s, nil
}

func (c *cursor) lengthPrefixed(size int) ([]byte, error) {
	var n int
	switch size {
	case 2:
		v, err := c.u16()
		if err != nil {
			return nil, err
		}
		n = int(v)
	case 4:
		v, err := c.u32()
		if err != nil {
			return nil, err
		}
		n = int(v)
	default:
		return nil, fmt.Errorf("rsocket: unsupported prefix size %d", size)
	}
	if err := c.need(n); err != nil {
		return nil, err
	}
	v := append([]byte(nil), c.buf[c.pos:c.pos+n]...)
	c.pos += n
	return v, nil
}

func (c *cursor) rest() []byte {
	v := append([]byte(nil), c.buf[c.pos:]...)
	c.pos = len(c.buf)
	return v
}

func (c *cursor) remain() error {
	if c.pos != len(c.buf) {
		return fmt.Errorf("rsocket: %d trailing byte(s) in frame", len(c.buf)-c.pos)
	}
	return nil
}

// payload reads an optional 24 bit length prefixed metadata block followed by
// the remaining bytes as data.
func (c *cursor) payload(hasMetadata bool) (metadata, data []byte, err error) {
	if hasMetadata {
		if err := c.need(3); err != nil {
			return nil, nil, err
		}
		n := int(uint32(c.buf[c.pos])<<16 |
			uint32(c.buf[c.pos+1])<<8 |
			uint32(c.buf[c.pos+2]))
		c.pos += 3
		if n > maxMetadataLen-1 {
			return nil, nil, ErrMetadataTooLarge
		}
		if err := c.need(n); err != nil {
			return nil, nil, ErrShortFrame
		}
		metadata = append([]byte(nil), c.buf[c.pos:c.pos+n]...)
		c.pos += n
	}
	data = c.rest()
	return metadata, data, nil
}

// encodePayloadBody appends the optional 24 bit metadata length prefix and
// payload body.
func encodePayloadBody(dst, metadata, data []byte) []byte {
	if len(metadata) > 0 {
		dst = appendU24(dst, uint32(len(metadata)))
		dst = append(dst, metadata...)
	}
	return append(dst, data...)
}

func appendU24(dst []byte, v uint32) []byte {
	return append(dst, byte(v>>16), byte(v>>8), byte(v))
}

func appendU32(dst []byte, v uint32) []byte {
	return binary.BigEndian.AppendUint32(dst, v)
}
