package wgverify

import (
	"encoding/binary"
	"errors"
	"fmt"
)

// FrameType identifies a WireGuard UDP message class. On the wire the type is
// a single byte at offset 0 followed by three reserved bytes; for types 1..4
// this is indistinguishable from a little-endian uint32 type word whose high
// three bytes are zero.
type FrameType uint8

const (
	// FrameTypeInitiation is a Type 1 Handshake Initiation (strictly 148 bytes).
	FrameTypeInitiation FrameType = 1
	// FrameTypeResponse is a Type 2 Handshake Response (strictly 92 bytes).
	FrameTypeResponse FrameType = 2
	// FrameTypeCookieReply is a Type 3 Cookie Reply (strictly 64 bytes).
	FrameTypeCookieReply FrameType = 3
	// FrameTypeTransport is a Type 4 Transport Data frame (>= 32 bytes and a
	// 16-byte aligned ciphertext).
	FrameTypeTransport FrameType = 4
)

// Wire layout offsets and canonical sizes. All multi-byte integers except the
// TAI64N timestamp are little-endian, matching WireGuard.
const (
	frameTypeByteOffset = 0
	reservedOffset      = 1
	reservedSize        = 3
	commonHeaderSize    = 4 // type byte + 3 reserved bytes

	// InitiationSize is the exact Type 1 frame length.
	InitiationSize = 148
	// ResponseSize is the exact Type 2 frame length.
	ResponseSize = 92
	// CookieReplySize is the exact Type 3 frame length.
	CookieReplySize = 64
	// TransportHeaderSize is the Type 4 fixed header: type(1)+reserved(3),
	// receiver index (4) and counter (8).
	TransportHeaderSize = 16

	MACSize = 16

	// Type 1 fields.
	InitiationSenderIndexOffset  = 4
	InitiationEphemeralOffset    = 8
	InitiationEphemeralSize      = 32
	InitiationEncStaticOffset    = 40
	InitiationEncStaticSize      = 48 // 32-byte static key + 16-byte Poly1305 tag
	InitiationTimestampOffset    = 88
	InitiationTimestampFieldSize = 28 // 12-byte TAI64N + 16-byte AEAD tag slot
	TAI64NSize                   = 12
	InitiationMAC1Offset         = 116
	InitiationMAC2Offset         = 132

	// Type 2 fields.
	ResponseSenderIndexOffset   = 4
	ResponseReceiverIndexOffset = 8
	ResponseEphemeralOffset     = 12
	ResponseEphemeralSize       = 32
	ResponseEncNothingOffset    = 44
	ResponseEncNothingSize      = 16 // empty plaintext + Poly1305 tag
	ResponseMAC1Offset          = 60
	ResponseMAC2Offset          = 76

	// Type 3 fields.
	CookieReceiverIndexOffset = 4
	CookieNonceOffset         = 8
	CookieNonceSize           = 24
	CookieTokenOffset         = 32
	CookieTokenSize           = 32 // cookie slot (encrypted cookie + tag in WG)

	// Type 4 fields.
	TransportReceiverIndexOffset = 4
	TransportCounterOffset       = 8
	TransportCiphertextOffset    = 16
)

// Sentinel parsing errors. Callers can use errors.Is to classify drops.
var (
	// ErrFrameTooShort is returned when a frame cannot even carry the header.
	ErrFrameTooShort = errors.New("wgverify: frame is too short")
	// ErrUnknownFrameType is returned for any type byte outside 1..4.
	ErrUnknownFrameType = errors.New("wgverify: unknown WireGuard frame type")
	// ErrReservedNotZero is returned when the three reserved_zero bytes are nonzero.
	ErrReservedNotZero = errors.New("wgverify: reserved_zero bytes must all be zero")
	// ErrFrameLength is returned when a fixed-type frame has a non-canonical length.
	ErrFrameLength = errors.New("wgverify: non-canonical frame length")
	// ErrCiphertextAlignment is returned when Type 4 ciphertext is not 16-byte aligned.
	ErrCiphertextAlignment = errors.New("wgverify: transport ciphertext must be 16-byte aligned")
	// ErrTAI64NLength is returned when a TAI64N timestamp is not 12 bytes.
	ErrTAI64NLength = errors.New("wgverify: TAI64N timestamp must be exactly 12 bytes")
)

// FrameTypeName returns the canonical WireGuard name for a type.
func FrameTypeName(t FrameType) string {
	switch t {
	case FrameTypeInitiation:
		return "Handshake Initiation"
	case FrameTypeResponse:
		return "Handshake Response"
	case FrameTypeCookieReply:
		return "Cookie Reply"
	case FrameTypeTransport:
		return "Transport Data"
	default:
		return "Unknown"
	}
}

// Packet is a parsed raw UDP frame together with its typed view.
type Packet struct {
	Type        FrameType
	Raw         []byte
	Initiation  *Initiation
	Response    *Response
	CookieReply *CookieReply
	Transport   *Transport
}

// ParseFrame strictly parses a raw WireGuard UDP payload. It validates the
// type byte, the three reserved_zero bytes and the canonical length rules.
// The returned typed view shares the input slice (no copying).
func ParseFrame(raw []byte) (*Packet, error) {
	if len(raw) < commonHeaderSize {
		return nil, fmt.Errorf("%w: got %d bytes, need at least %d", ErrFrameTooShort, len(raw), commonHeaderSize)
	}

	frameType := FrameType(raw[frameTypeByteOffset])
	if frameType < FrameTypeInitiation || frameType > FrameTypeTransport {
		return nil, fmt.Errorf("%w: type byte 0x%02x", ErrUnknownFrameType, raw[frameTypeByteOffset])
	}
	for i := reservedOffset; i < reservedOffset+reservedSize; i++ {
		if raw[i] != 0 {
			return nil, fmt.Errorf("%w: reserved byte at offset %d is 0x%02x", ErrReservedNotZero, i, raw[i])
		}
	}

	pkt := &Packet{Type: frameType, Raw: raw}
	switch frameType {
	case FrameTypeInitiation:
		if len(raw) != InitiationSize {
			return nil, fmt.Errorf("%w: Type 1 %s must be %d bytes, got %d",
				ErrFrameLength, FrameTypeName(frameType), InitiationSize, len(raw))
		}
		pkt.Initiation = &Initiation{Raw: raw}

	case FrameTypeResponse:
		if len(raw) != ResponseSize {
			return nil, fmt.Errorf("%w: Type 2 %s must be %d bytes, got %d",
				ErrFrameLength, FrameTypeName(frameType), ResponseSize, len(raw))
		}
		pkt.Response = &Response{Raw: raw}

	case FrameTypeCookieReply:
		if len(raw) != CookieReplySize {
			return nil, fmt.Errorf("%w: Type 3 %s must be %d bytes, got %d",
				ErrFrameLength, FrameTypeName(frameType), CookieReplySize, len(raw))
		}
		pkt.CookieReply = &CookieReply{Raw: raw}

	case FrameTypeTransport:
		if len(raw) < 32 {
			return nil, fmt.Errorf("%w: Type 4 Transport Data must be at least 32 bytes, got %d",
				ErrFrameLength, len(raw))
		}
		ciphertextLen := len(raw) - TransportCiphertextOffset
		if ciphertextLen%MACSize != 0 {
			return nil, fmt.Errorf("%w: ciphertext length %d is not a multiple of %d",
				ErrCiphertextAlignment, ciphertextLen, MACSize)
		}
		pkt.Transport = &Transport{Raw: raw}
	}

	return pkt, nil
}

// Initiation is a Type 1 Handshake Initiation frame view (148 bytes).
type Initiation struct {
	Raw []byte
}

func (f *Initiation) SenderIndex() uint32 {
	return binary.LittleEndian.Uint32(f.Raw[InitiationSenderIndexOffset:])
}

func (f *Initiation) EphemeralPub() [InitiationEphemeralSize]byte {
	var key [InitiationEphemeralSize]byte
	copy(key[:], f.Raw[InitiationEphemeralOffset:InitiationEphemeralOffset+InitiationEphemeralSize])
	return key
}

// EncryptedStatic returns the 48-byte encrypted static public key field.
func (f *Initiation) EncryptedStatic() []byte {
	return f.Raw[InitiationEncStaticOffset : InitiationEncStaticOffset+InitiationEncStaticSize]
}

// TimestampField returns the full 28-byte timestamp slot (12-byte TAI64N
// followed by the 16-byte AEAD tag slot in the full WireGuard protocol).
func (f *Initiation) TimestampField() []byte {
	return f.Raw[InitiationTimestampOffset : InitiationTimestampOffset+InitiationTimestampFieldSize]
}

// TAI64NBytes returns the 12-byte big-endian TAI64N timestamp carried at
// the head of the timestamp field.
func (f *Initiation) TAI64NBytes() [TAI64NSize]byte {
	var ts [TAI64NSize]byte
	copy(ts[:], f.Raw[InitiationTimestampOffset:InitiationTimestampOffset+TAI64NSize])
	return ts
}

// TAI64N decodes the frame timestamp.
func (f *Initiation) TAI64N() (TAI64N, error) {
	timestampBytes := f.TAI64NBytes()
	return DecodeTAI64N(timestampBytes[:])
}

func (f *Initiation) MAC1() [MACSize]byte {
	var mac [MACSize]byte
	copy(mac[:], f.Raw[InitiationMAC1Offset:InitiationMAC1Offset+MACSize])
	return mac
}

func (f *Initiation) MAC2() [MACSize]byte {
	var mac [MACSize]byte
	copy(mac[:], f.Raw[InitiationMAC2Offset:InitiationMAC2Offset+MACSize])
	return mac
}

// MAC1Prefix is the byte range covered by MAC1 (everything before MAC1).
func (f *Initiation) MAC1Prefix() []byte { return f.Raw[:InitiationMAC1Offset] }

// MAC2Prefix is the byte range covered by MAC2 (everything before MAC2,
// including the MAC1 field).
func (f *Initiation) MAC2Prefix() []byte { return f.Raw[:InitiationMAC2Offset] }

// Response is a Type 2 Handshake Response frame view (92 bytes).
type Response struct {
	Raw []byte
}

func (f *Response) SenderIndex() uint32 {
	return binary.LittleEndian.Uint32(f.Raw[ResponseSenderIndexOffset:])
}

func (f *Response) ReceiverIndex() uint32 {
	return binary.LittleEndian.Uint32(f.Raw[ResponseReceiverIndexOffset:])
}

func (f *Response) EphemeralPub() [ResponseEphemeralSize]byte {
	var key [ResponseEphemeralSize]byte
	copy(key[:], f.Raw[ResponseEphemeralOffset:ResponseEphemeralOffset+ResponseEphemeralSize])
	return key
}

// EncryptedNothing returns the 16-byte encrypted-empty field (Poly1305 tag).
func (f *Response) EncryptedNothing() []byte {
	return f.Raw[ResponseEncNothingOffset : ResponseEncNothingOffset+ResponseEncNothingSize]
}

func (f *Response) MAC1() [MACSize]byte {
	var mac [MACSize]byte
	copy(mac[:], f.Raw[ResponseMAC1Offset:ResponseMAC1Offset+MACSize])
	return mac
}

func (f *Response) MAC2() [MACSize]byte {
	var mac [MACSize]byte
	copy(mac[:], f.Raw[ResponseMAC2Offset:ResponseMAC2Offset+MACSize])
	return mac
}

func (f *Response) MAC1Prefix() []byte { return f.Raw[:ResponseMAC1Offset] }

func (f *Response) MAC2Prefix() []byte { return f.Raw[:ResponseMAC2Offset] }

// CookieReply is a Type 3 Cookie Reply frame view (64 bytes).
type CookieReply struct {
	Raw []byte
}

func (f *CookieReply) ReceiverIndex() uint32 {
	return binary.LittleEndian.Uint32(f.Raw[CookieReceiverIndexOffset:])
}

func (f *CookieReply) Nonce() [CookieNonceSize]byte {
	var nonce [CookieNonceSize]byte
	copy(nonce[:], f.Raw[CookieNonceOffset:CookieNonceOffset+CookieNonceSize])
	return nonce
}

// CookieToken returns the 32-byte cookie token slot. In full WireGuard this
// is the XChaCha20-Poly1305 encrypted cookie; this verification profile carries
// the derived source-IP cookie token directly.
func (f *CookieReply) CookieToken() [CookieTokenSize]byte {
	var cookie [CookieTokenSize]byte
	copy(cookie[:], f.Raw[CookieTokenOffset:CookieTokenOffset+CookieTokenSize])
	return cookie
}

// Transport is a Type 4 Transport Data frame view.
type Transport struct {
	Raw []byte
}

func (f *Transport) ReceiverIndex() uint32 {
	return binary.LittleEndian.Uint32(f.Raw[TransportReceiverIndexOffset:])
}

// Counter returns the 64-bit little-endian transport counter.
func (f *Transport) Counter() uint64 {
	return binary.LittleEndian.Uint64(f.Raw[TransportCounterOffset:])
}

// Ciphertext returns the aligned encrypted payload (plaintext plus the
// 16-byte Poly1305 tag in the full protocol).
func (f *Transport) Ciphertext() []byte {
	return f.Raw[TransportCiphertextOffset:]
}
