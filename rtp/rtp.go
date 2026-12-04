// Package rtp implements the wire codecs and receiver state machines needed
// by an embeddable real-time media server:
//
//   - RFC 3550 RTP fixed header, CSRC list and padding, plus RFC 8285
//     one-byte/two-byte header extensions;
//   - RFC 3550 RTCP compound packets (SR, RR, SDES, BYE) and RFC 4585
//     RTPFB Generic NACK feedback;
//   - the RFC 3550 Appendix A.1 extended sequence-number state machine
//     (max_seq/cycles/bad_seq/probation with MAX_DROPOUT/MAX_MISORDER
//     resets);
//   - RFC 3550 A.3/A.8 reception statistics: 8-bit fraction lost, 24-bit
//     signed cumulative lost and interarrival jitter J;
//   - a bounded adaptive jitter buffer and a throttled RFC 4585 NACK
//     generator.
//
// The package depends only on the Go standard library.
package rtp

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// RTP protocol constants (RFC 3550).
const (
	RTPVersion     = 2
	RTPHeaderLen   = 12 // fixed header size in bytes
	MaxCSRCCount   = 15 // CC is a 4-bit field
	MaxPayloadType = 127
)

// Wire-profile identifiers for RFC 8285 header extensions.
const (
	OneByteExtensionProfile uint16 = 0xBEDE
	TwoByteExtensionProfile uint16 = 0x1000
)

// Sentinel sequence state value used by the RFC 3550 A.1 reference code:
// bad_seq is initialized to RTPSeqMod+1 so that no 16-bit sequence equals it.
const RTPSeqMod uint32 = 1 << 16

// Protocol errors returned by the strict decoders.
var (
	ErrShortPacket    = errors.New("rtp: packet shorter than the RTP fixed header")
	ErrBadVersion     = errors.New("rtp: unsupported RTP version (want 2)")
	ErrBadCSRC        = errors.New("rtp: CSRC list overruns packet")
	ErrBadExtension   = errors.New("rtp: malformed RTP header extension")
	ErrBadPadding     = errors.New("rtp: invalid RTP padding length")
	ErrBadExtensionID = errors.New("rtp: reserved header extension element identifier")
	ErrExtensionShort = errors.New("rtp: header extension element overruns extension data")
	ErrInvalidConfig  = errors.New("rtp: invalid configuration")
)

// ExtensionFormat selects the RFC 8285 encoding used for Extension elements.
type ExtensionFormat uint8

const (
	// ExtensionFormatAuto picks the one-byte format when every element fits
	// (IDs 1..14, data length 1..16), otherwise the two-byte format.
	ExtensionFormatAuto ExtensionFormat = iota
	// ExtensionFormatOneByte forces the 0xBEDE one-byte profile.
	ExtensionFormatOneByte
	// ExtensionFormatTwoByte forces the 0x1000 two-byte profile.
	ExtensionFormatTwoByte
)

// Extension is one decoded RFC 8285 header extension element. The Data slice
// aliases the input buffer passed to UnmarshalPacket.
type Extension struct {
	ID   uint8
	Data []byte
}

// Packet is a decoded RTP packet (RFC 3550 section 5.1).
type Packet struct {
	Version        int
	Padding        bool
	Extension      bool
	Marker         bool
	PayloadType    uint8
	SequenceNumber uint16
	Timestamp      uint32
	SSRC           uint32
	CSRC           []uint32

	// Extensions holds the decoded RFC 8285 elements when the extension
	// profile is OneByteExtensionProfile or TwoByteExtensionProfile.
	Extensions []Extension
	// ExtensionFormat controls how Extensions are encoded by Marshal.
	ExtensionFormat ExtensionFormat
	// RawProfile is the 16-bit extension profile found on the wire.
	RawProfile uint16
	// RawExtension is the opaque extension payload for profiles that are
	// not RFC 8285 one/two-byte formats (or when set explicitly). It must
	// be a multiple of 4 bytes when marshaled.
	RawExtension []byte

	// Payload is the RTP payload after CSRC, extensions and padding. It
	// aliases the decoder input.
	Payload []byte

	// PaddingSize is the number of trailing padding octets (including the
	// final octet that encodes the count). Zero means no padding.
	PaddingSize int

	// extWireLen is the decoded RFC 3550 extension payload length in bytes
	// (including any alignment padding); zero when the X bit is clear.
	extWireLen int
}

// HeaderLength returns the total length of the fixed header, CSRC list and
// RFC 3550 extension header (including extension data) in bytes.
func (p *Packet) HeaderLength() int {
	n := RTPHeaderLen + 4*len(p.CSRC)
	if p.extWireLen > 0 {
		return n + 4 + p.extWireLen
	}
	if p.RawExtension != nil {
		return n + 4 + len(p.RawExtension)
	}
	if len(p.Extensions) > 0 {
		if _, data, has, err := p.buildExtension(); err == nil && has {
			return n + 4 + len(data)
		}
	}
	return n
}

// UnmarshalPacket strictly decodes one RTP packet. Truncated structures,
// unsupported versions, reserved extension identifiers and inconsistent
// padding are rejected.
func UnmarshalPacket(data []byte) (*Packet, error) {
	if len(data) < RTPHeaderLen {
		return nil, ErrShortPacket
	}
	first := data[0]
	if first>>6 != RTPVersion {
		return nil, fmt.Errorf("%w: got %d", ErrBadVersion, first>>6)
	}
	paddingBit := first&0x20 != 0
	extensionBit := first&0x10 != 0
	cc := int(first & 0x0f)
	if cc > MaxCSRCCount {
		return nil, ErrBadCSRC
	}

	headerEnd := RTPHeaderLen + 4*cc
	if len(data) < headerEnd {
		return nil, fmt.Errorf("%w: need %d bytes, have %d", ErrBadCSRC, headerEnd, len(data))
	}

	p := &Packet{
		Version:        RTPVersion,
		Padding:        paddingBit,
		Extension:      extensionBit,
		Marker:         data[1]&0x80 != 0,
		PayloadType:    data[1] & 0x7f,
		SequenceNumber: binary.BigEndian.Uint16(data[2:4]),
		Timestamp:      binary.BigEndian.Uint32(data[4:8]),
		SSRC:           binary.BigEndian.Uint32(data[8:12]),
	}

	p.CSRC = make([]uint32, cc)
	for i := 0; i < cc; i++ {
		p.CSRC[i] = binary.BigEndian.Uint32(data[RTPHeaderLen+4*i:])
	}

	offset := headerEnd
	if extensionBit {
		if len(data) < offset+4 {
			return nil, fmt.Errorf("%w: truncated extension header", ErrBadExtension)
		}
		profile := binary.BigEndian.Uint16(data[offset : offset+2])
		words := int(binary.BigEndian.Uint16(data[offset+2 : offset+4]))
		extLen := words * 4
		offset += 4
		if extLen < 0 || offset+extLen > len(data) {
			return nil, fmt.Errorf("%w: extension length %d overruns packet", ErrBadExtension, extLen)
		}
		extData := data[offset : offset+extLen]
		p.RawProfile = profile
		p.extWireLen = extLen
		switch profile {
		case OneByteExtensionProfile:
			elements, err := DecodeOneByteExtensions(extData)
			if err != nil {
				return nil, err
			}
			p.Extensions = elements
			p.ExtensionFormat = ExtensionFormatOneByte
		case TwoByteExtensionProfile:
			elements, err := DecodeTwoByteExtensions(extData)
			if err != nil {
				return nil, err
			}
			p.Extensions = elements
			p.ExtensionFormat = ExtensionFormatTwoByte
		default:
			p.RawExtension = extData
		}
		offset += extLen
	}

	payloadEnd := len(data)
	if paddingBit {
		pad := int(data[len(data)-1])
		if pad == 0 {
			return nil, fmt.Errorf("%w: padding count is zero", ErrBadPadding)
		}
		if pad > len(data)-offset {
			return nil, fmt.Errorf("%w: padding %d exceeds %d trailing bytes", ErrBadPadding, pad, len(data)-offset)
		}
		p.PaddingSize = pad
		payloadEnd = len(data) - pad
	}
	if payloadEnd < offset {
		return nil, fmt.Errorf("%w: padding consumes header", ErrBadPadding)
	}
	p.Payload = data[offset:payloadEnd]
	return p, nil
}

// Marshal serializes the packet. The returned slice is freshly allocated.
func (p *Packet) Marshal() ([]byte, error) {
	buf := make([]byte, 0, p.wireSize())
	out, err := p.MarshalTo(buf)
	if err != nil {
		return nil, err
	}
	return out, nil
}

// MarshalTo appends the serialized packet to dst and returns the result.
func (p *Packet) MarshalTo(dst []byte) ([]byte, error) {
	if len(p.CSRC) > MaxCSRCCount {
		return nil, fmt.Errorf("rtp: CSRC count %d exceeds 15", len(p.CSRC))
	}
	if p.PayloadType > MaxPayloadType {
		return nil, fmt.Errorf("rtp: payload type %d exceeds 127", p.PayloadType)
	}
	pad := p.PaddingSize
	if pad < 0 || pad > 255 {
		return nil, fmt.Errorf("%w: padding size %d", ErrBadPadding, pad)
	}

	profile, extData, hasExt, err := p.buildExtension()
	if err != nil {
		return nil, err
	}
	// RFC 3550 extension length is in 32-bit words.
	if len(extData)%4 != 0 {
		return nil, fmt.Errorf("%w: extension data length %d is not a multiple of 4", ErrBadExtension, len(extData))
	}
	if len(extData)/4 > 0xffff {
		return nil, fmt.Errorf("%w: extension too large", ErrBadExtension)
	}

	first := byte(RTPVersion << 6)
	if pad > 0 {
		first |= 0x20
	}
	if hasExt {
		first |= 0x10
	}
	first |= byte(len(p.CSRC))
	dst = append(dst, first)
	second := p.PayloadType & 0x7f
	if p.Marker {
		second |= 0x80
	}
	dst = append(dst, second)
	dst = appendUint16(dst, p.SequenceNumber)
	dst = appendUint32(dst, p.Timestamp)
	dst = appendUint32(dst, p.SSRC)
	for _, csrc := range p.CSRC {
		dst = appendUint32(dst, csrc)
	}
	if hasExt {
		dst = appendUint16(dst, profile)
		dst = appendUint16(dst, uint16(len(extData)/4))
		dst = append(dst, extData...)
	}
	dst = append(dst, p.Payload...)
	if pad > 0 {
		start := len(dst)
		dst = append(dst, make([]byte, pad)...)
		dst[start+pad-1] = byte(pad)
	}
	return dst, nil
}

func (p *Packet) wireSize() int {
	size := RTPHeaderLen + 4*len(p.CSRC) + len(p.Payload) + p.PaddingSize
	if p.RawExtension != nil {
		size += 4 + len(p.RawExtension)
	} else if len(p.Extensions) > 0 || p.Extension {
		if profile, extData, has, err := p.buildExtension(); err == nil && has {
			_ = profile
			size += 4 + len(extData)
		}
	}
	return size
}

func (p *Packet) buildExtension() (profile uint16, data []byte, has bool, err error) {
	if p.RawExtension != nil {
		return p.RawProfile, p.RawExtension, true, nil
	}
	if len(p.Extensions) == 0 && !p.Extension {
		return 0, nil, false, nil
	}
	format := p.ExtensionFormat
	if format == ExtensionFormatAuto {
		format = chooseExtensionFormat(p.Extensions)
	}
	switch format {
	case ExtensionFormatOneByte:
		data, err = EncodeOneByteExtensions(p.Extensions)
		if err != nil {
			return 0, nil, false, err
		}
		return OneByteExtensionProfile, padTo4(data), true, nil
	case ExtensionFormatTwoByte:
		data, err = EncodeTwoByteExtensions(p.Extensions)
		if err != nil {
			return 0, nil, false, err
		}
		return TwoByteExtensionProfile, padTo4(data), true, nil
	default:
		return 0, nil, false, fmt.Errorf("rtp: unknown extension format %d", format)
	}
}

func chooseExtensionFormat(elements []Extension) ExtensionFormat {
	for _, e := range elements {
		if e.ID < 1 || e.ID > 14 || len(e.Data) < 1 || len(e.Data) > 16 {
			return ExtensionFormatTwoByte
		}
	}
	return ExtensionFormatOneByte
}

func padTo4(b []byte) []byte {
	if rem := len(b) % 4; rem != 0 {
		return append(b, make([]byte, 4-rem)...)
	}
	return b
}

func appendUint16(dst []byte, v uint16) []byte {
	var buf [2]byte
	binary.BigEndian.PutUint16(buf[:], v)
	return append(dst, buf[:]...)
}

func appendUint32(dst []byte, v uint32) []byte {
	var buf [4]byte
	binary.BigEndian.PutUint32(buf[:], v)
	return append(dst, buf[:]...)
}
