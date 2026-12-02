// Package radius implements the RFC 2865/2866/2869 RADIUS wire codec,
// User-Password obfuscation, vendor-specific and long attributes,
// authenticator verification, and a short-lived replay cache.
//
// The package depends only on the Go standard library.
package radius

import (
	"encoding/binary"
	"errors"
	"fmt"
)

const (
	// HeaderSize is the fixed RADIUS header size in octets.
	HeaderSize = 20
	// AuthenticatorSize is the size of every RADIUS Authenticator field.
	AuthenticatorSize = 16
	// MinPacketLength is the smallest legal RADIUS packet length.
	MinPacketLength = 20
	// MaxPacketLength is the RFC 2865 maximum RADIUS packet length.
	MaxPacketLength = 4096
	// MaxAttributeValueLength is the largest value that fits in one
	// classic one-byte-length TLV (255 total length minus type/length).
	MaxAttributeValueLength = 253
)

// Code identifies a RADIUS packet type.
type Code uint8

// RADIUS packet codes from RFC 2865 and RFC 2866.
const (
	CodeAccessRequest      Code = 1
	CodeAccessAccept       Code = 2
	CodeAccessReject       Code = 3
	CodeAccountingRequest  Code = 4
	CodeAccountingResponse Code = 5
	CodeAccessChallenge    Code = 11
	CodeStatusServer       Code = 12
	CodeStatusClient       Code = 13
)

// String returns the canonical RADIUS code name.
func (c Code) String() string {
	switch c {
	case CodeAccessRequest:
		return "Access-Request"
	case CodeAccessAccept:
		return "Access-Accept"
	case CodeAccessReject:
		return "Access-Reject"
	case CodeAccountingRequest:
		return "Accounting-Request"
	case CodeAccountingResponse:
		return "Accounting-Response"
	case CodeAccessChallenge:
		return "Access-Challenge"
	case CodeStatusServer:
		return "Status-Server"
	case CodeStatusClient:
		return "Status-Client"
	default:
		return fmt.Sprintf("Code(%d)", uint8(c))
	}
}

// Sentinel errors allow callers to use errors.Is. Malformed packets are
// always returned as errors rather than causing panics.
var (
	ErrNilPacket               = errors.New("radius: nil packet")
	ErrEmptySecret             = errors.New("radius: shared secret must not be empty")
	ErrShortHeader             = errors.New("radius: packet is shorter than the 20-byte header")
	ErrLengthOutOfRange        = errors.New("radius: header Length is outside the received packet or protocol limit")
	ErrTruncatedAttribute      = errors.New("radius: truncated attribute header")
	ErrInvalidAttributeLength  = errors.New("radius: attribute length is less than two")
	ErrAttributeOutOfBounds    = errors.New("radius: attribute value extends beyond packet Length")
	ErrPacketTooLarge          = errors.New("radius: encoded packet exceeds 4096 octets")
	ErrAttributeTooLarge       = errors.New("radius: classic attribute value exceeds 253 octets")
	ErrMessageAuthenticator    = errors.New("radius: Message-Authenticator verification failed")
	ErrResponseAuthenticator   = errors.New("radius: Response Authenticator verification failed")
	ErrAccountingAuthenticator = errors.New("radius: Accounting-Request Authenticator verification failed")
)

// Attribute is one decoded RADIUS TLV. Value excludes the Type and
// Length octets.
type Attribute struct {
	Type  uint8
	Value []byte
}

// AVP is the common alias for a RADIUS attribute/AVP.
type AVP = Attribute

// Clone returns a copy whose Value does not alias the receiver.
func (a Attribute) Clone() Attribute {
	return Attribute{Type: a.Type, Value: append([]byte(nil), a.Value...)}
}

// Packet is a decoded or encodable RADIUS packet.
type Packet struct {
	Code          Code
	Identifier    uint8
	Authenticator [16]byte
	Attributes    []Attribute
}

// RADIUSPacket is an intuitive alias for Packet.
type RADIUSPacket = Packet

// NewPacket creates a packet with no attributes.
func NewPacket(code Code, identifier uint8) *Packet {
	return &Packet{Code: code, Identifier: identifier}
}

// Clone returns a deep copy of the packet.
func (p *Packet) Clone() *Packet {
	if p == nil {
		return nil
	}
	clone := &Packet{
		Code:          p.Code,
		Identifier:    p.Identifier,
		Authenticator: p.Authenticator,
		Attributes:    make([]Attribute, len(p.Attributes)),
	}
	for i, attribute := range p.Attributes {
		clone.Attributes[i] = attribute.Clone()
	}
	return clone
}

// GetAttribute returns the first attribute with the requested type.
// The returned Attribute is a copy.
func (p *Packet) GetAttribute(attributeType uint8) (Attribute, bool) {
	if p == nil {
		return Attribute{}, false
	}
	for _, attribute := range p.Attributes {
		if attribute.Type == attributeType {
			return attribute.Clone(), true
		}
	}
	return Attribute{}, false
}

// AttributesOf returns copies of all attributes with the requested type,
// preserving wire order.
func (p *Packet) AttributesOf(attributeType uint8) []Attribute {
	if p == nil {
		return nil
	}
	result := make([]Attribute, 0)
	for _, attribute := range p.Attributes {
		if attribute.Type == attributeType {
			result = append(result, attribute.Clone())
		}
	}
	return result
}

// AddAttribute appends an attribute. The supplied value is copied.
func (p *Packet) AddAttribute(attribute Attribute) {
	if p == nil {
		return
	}
	p.Attributes = append(p.Attributes, attribute.Clone())
}

// SetAttribute replaces the first attribute of the same type, or appends
// the attribute when no matching type exists.
func (p *Packet) SetAttribute(attribute Attribute) {
	if p == nil {
		return
	}
	for i := range p.Attributes {
		if p.Attributes[i].Type == attribute.Type {
			p.Attributes[i] = attribute.Clone()
			return
		}
	}
	p.AddAttribute(attribute)
}

// RemoveAttributes removes every attribute of the requested type.
func (p *Packet) RemoveAttributes(attributeType uint8) {
	if p == nil {
		return
	}
	kept := make([]Attribute, 0, len(p.Attributes))
	for _, attribute := range p.Attributes {
		if attribute.Type != attributeType {
			kept = append(kept, attribute)
		}
	}
	p.Attributes = kept
}

// DecodePacket strictly parses the 20-byte header and the complete TLV
// chain inside the declared Length. Octets after Length are treated as
// RFC 2865 padding and ignored.
func DecodePacket(data []byte) (*Packet, error) {
	if len(data) < HeaderSize {
		return nil, fmt.Errorf("%w: got %d bytes", ErrShortHeader, len(data))
	}

	length := int(binary.BigEndian.Uint16(data[2:4]))
	if length < MinPacketLength || length > MaxPacketLength {
		return nil, fmt.Errorf("%w: Length=%d", ErrLengthOutOfRange, length)
	}
	if length > len(data) {
		return nil, fmt.Errorf("%w: Length=%d but datagram has %d bytes", ErrLengthOutOfRange, length, len(data))
	}

	packet := &Packet{
		Code:       Code(data[0]),
		Identifier: data[1],
	}
	copy(packet.Authenticator[:], data[4:HeaderSize])

	attributes := make([]Attribute, 0)
	offset := HeaderSize
	for offset < length {
		if length-offset < 2 {
			return nil, fmt.Errorf("%w at attribute offset %d", ErrTruncatedAttribute, offset)
		}

		attributeType := data[offset]
		attributeLength := int(data[offset+1])
		if attributeLength < 2 {
			return nil, fmt.Errorf("%w at offset %d: Length=%d", ErrInvalidAttributeLength, offset, attributeLength)
		}
		attributeEnd := offset + attributeLength
		if attributeEnd > length {
			return nil, fmt.Errorf("%w: type=%d offset=%d Length=%d end=%d packetLength=%d",
				ErrAttributeOutOfBounds, attributeType, offset, attributeLength, attributeEnd, length)
		}

		value := make([]byte, attributeLength-2)
		copy(value, data[offset+2:attributeEnd])
		attributes = append(attributes, Attribute{Type: attributeType, Value: value})
		offset = attributeEnd
	}

	packet.Attributes = attributes
	return packet, nil
}

// ParsePacket is an alias for DecodePacket.
func ParsePacket(data []byte) (*Packet, error) { return DecodePacket(data) }

// Decode is a short alias for DecodePacket.
func Decode(data []byte) (*Packet, error) { return DecodePacket(data) }

// Parse is a short alias for DecodePacket.
func Parse(data []byte) (*Packet, error) { return DecodePacket(data) }

// EncodePacket serializes the packet into one RADIUS datagram. Classic
// attribute values must be at most 253 octets; use the fragmentation
// helpers for larger logical values.
func EncodePacket(packet *Packet) ([]byte, error) {
	if packet == nil {
		return nil, ErrNilPacket
	}

	attributeBytes := 0
	for _, attribute := range packet.Attributes {
		if len(attribute.Value) > MaxAttributeValueLength {
			return nil, fmt.Errorf("%w: type=%d value=%d", ErrAttributeTooLarge, attribute.Type, len(attribute.Value))
		}
		attributeBytes += 2 + len(attribute.Value)
	}

	totalLength := HeaderSize + attributeBytes
	if totalLength > MaxPacketLength {
		return nil, fmt.Errorf("%w: encoded length=%d", ErrPacketTooLarge, totalLength)
	}

	data := make([]byte, totalLength)
	data[0] = byte(packet.Code)
	data[1] = packet.Identifier
	binary.BigEndian.PutUint16(data[2:4], uint16(totalLength))
	copy(data[4:HeaderSize], packet.Authenticator[:])

	offset := HeaderSize
	for _, attribute := range packet.Attributes {
		data[offset] = attribute.Type
		data[offset+1] = byte(2 + len(attribute.Value))
		copy(data[offset+2:], attribute.Value)
		offset += 2 + len(attribute.Value)
	}
	return data, nil
}

// Encode is a short alias for EncodePacket.
func Encode(packet *Packet) ([]byte, error) { return EncodePacket(packet) }

// MarshalPacket is an alias for EncodePacket.
func MarshalPacket(packet *Packet) ([]byte, error) { return EncodePacket(packet) }

// Encode serializes the packet.
func (p *Packet) Encode() ([]byte, error) { return EncodePacket(p) }

// Marshal serializes the packet.
func (p *Packet) Marshal() ([]byte, error) { return EncodePacket(p) }

// Serialize serializes the packet.
func (p *Packet) Serialize() ([]byte, error) { return EncodePacket(p) }

// declaredPacket returns the RFC-declared prefix after validating the
// fixed header and Length bounds.
func declaredPacket(data []byte) ([]byte, error) {
	if len(data) < HeaderSize {
		return nil, fmt.Errorf("%w: got %d bytes", ErrShortHeader, len(data))
	}
	length := int(binary.BigEndian.Uint16(data[2:4]))
	if length < MinPacketLength || length > MaxPacketLength || length > len(data) {
		return nil, fmt.Errorf("%w: Length=%d datagram=%d", ErrLengthOutOfRange, length, len(data))
	}
	return data[:length], nil
}
