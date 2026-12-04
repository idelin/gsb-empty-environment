package ice

import (
	"encoding/binary"
	"errors"
	"fmt"
	"net"
)

const (
	stunMagicCookie uint32 = 0x2112A442

	attrMappedAddress    uint16 = 0x0001
	attrErrorCode        uint16 = 0x0009
	attrXORMappedAddress uint16 = 0x0020
	attrPriority         uint16 = 0x0024
	attrUseCandidate     uint16 = 0x0025
	attrIceControlled    uint16 = 0x8029
	attrIceControlling   uint16 = 0x802A
)

const (
	StunBindingRequest         uint16 = 0x0001
	StunBindingSuccessResponse uint16 = 0x0101
	StunBindingErrorResponse   uint16 = 0x0111
)

// ErrInvalidSTUN indicates a malformed STUN message.
var ErrInvalidSTUN = errors.New("ice: invalid STUN message")

// Attribute is one STUN TLV attribute.
type Attribute struct {
	Type  uint16
	Value []byte
}

// STUNMessage is the subset of RFC 5389/8445 messages used by this package.
type STUNMessage struct {
	Type          uint16
	TransactionID [12]byte
	Attributes    []Attribute
}

// NewBindingRequest creates a Binding Request with a random-looking caller
// supplied transaction ID.
func NewBindingRequest(transactionID [12]byte) *STUNMessage {
	return &STUNMessage{Type: StunBindingRequest, TransactionID: transactionID}
}

// NewBindingSuccessResponse creates a Binding Success Response and encodes
// the observed source as XOR-MAPPED-ADDRESS.
func NewBindingSuccessResponse(transactionID [12]byte, source Endpoint) (*STUNMessage, error) {
	message := &STUNMessage{Type: StunBindingSuccessResponse, TransactionID: transactionID}
	addressValue, err := encodeXORMappedAddress(source, transactionID)
	if err != nil {
		return nil, err
	}
	message.Attributes = append(message.Attributes, Attribute{Type: attrXORMappedAddress, Value: addressValue})
	return message, nil
}

// NewBindingErrorResponse creates a Binding Error Response with ERROR-CODE.
func NewBindingErrorResponse(transactionID [12]byte, code int, reason string) *STUNMessage {
	class := byte(code / 100)
	number := byte(code % 100)
	value := make([]byte, 4+len(reason))
	value[2] = class
	value[3] = number
	copy(value[4:], reason)
	message := &STUNMessage{Type: StunBindingErrorResponse, TransactionID: transactionID}
	message.Attributes = append(message.Attributes, Attribute{Type: attrErrorCode, Value: value})
	return message
}

// AddUint32 appends a 32-bit attribute.
func (m *STUNMessage) AddUint32(attributeType uint16, value uint32) {
	raw := make([]byte, 4)
	binary.BigEndian.PutUint32(raw, value)
	m.Attributes = append(m.Attributes, Attribute{Type: attributeType, Value: raw})
}

// AddRoleAttribute appends ICE-CONTROLLING or ICE-CONTROLLED carrying the
// 64-bit Tie-Breaker.
func (m *STUNMessage) AddRoleAttribute(role Role, tieBreaker uint64) {
	raw := make([]byte, 8)
	binary.BigEndian.PutUint64(raw, tieBreaker)
	if role == RoleControlling {
		m.Attributes = append(m.Attributes, Attribute{Type: attrIceControlling, Value: raw})
	} else {
		m.Attributes = append(m.Attributes, Attribute{Type: attrIceControlled, Value: raw})
	}
}

// AddUseCandidate appends the zero-length USE-CANDIDATE attribute.
func (m *STUNMessage) AddUseCandidate() {
	m.Attributes = append(m.Attributes, Attribute{Type: attrUseCandidate})
}

// HasAttribute reports whether the message contains attributeType.
func (m *STUNMessage) HasAttribute(attributeType uint16) bool {
	_, ok := m.Attribute(attributeType)
	return ok
}

// Attribute returns the first attribute of the given type.
func (m *STUNMessage) Attribute(attributeType uint16) (Attribute, bool) {
	for _, attribute := range m.Attributes {
		if attribute.Type == attributeType {
			return attribute, true
		}
	}
	return Attribute{}, false
}

// HasUseCandidate reports the RFC 8445 nomination flag.
func (m *STUNMessage) HasUseCandidate() bool {
	return m.HasAttribute(attrUseCandidate)
}

// Uint32Attribute returns the first uint32 attribute value.
func (m *STUNMessage) Uint32Attribute(attributeType uint16) (uint32, bool) {
	attribute, ok := m.Attribute(attributeType)
	if !ok || len(attribute.Value) < 4 {
		return 0, false
	}
	return binary.BigEndian.Uint32(attribute.Value[:4]), true
}

// RoleAttribute returns the ICE role and 64-bit Tie-Breaker carried by the
// request or role-conflict error response.
func (m *STUNMessage) RoleAttribute() (Role, uint64, bool) {
	if attribute, ok := m.Attribute(attrIceControlling); ok && len(attribute.Value) == 8 {
		return RoleControlling, binary.BigEndian.Uint64(attribute.Value), true
	}
	if attribute, ok := m.Attribute(attrIceControlled); ok && len(attribute.Value) == 8 {
		return RoleControlled, binary.BigEndian.Uint64(attribute.Value), true
	}
	return "", 0, false
}

// ErrorCode returns the STUN error code and reason phrase.
func (m *STUNMessage) ErrorCode() (int, string, bool) {
	attribute, ok := m.Attribute(attrErrorCode)
	if !ok || len(attribute.Value) < 4 {
		return 0, "", false
	}
	class := int(attribute.Value[2])
	number := int(attribute.Value[3])
	reason := string(attribute.Value[4:])
	return class*100 + number, reason, true
}

// XORMappedAddress decodes XOR-MAPPED-ADDRESS using the message transaction.
func (m *STUNMessage) XORMappedAddress() (Endpoint, bool) {
	attribute, ok := m.Attribute(attrXORMappedAddress)
	if !ok {
		attribute, ok = m.Attribute(attrMappedAddress)
		if !ok {
			return Endpoint{}, false
		}
		return decodeAddressAttribute(attribute.Value, false, m.TransactionID)
	}
	return decodeAddressAttribute(attribute.Value, true, m.TransactionID)
}

// Encode serializes the STUN message with 4-byte attribute padding.
func (m *STUNMessage) Encode() ([]byte, error) {
	attributeBytes := 0
	for _, attribute := range m.Attributes {
		if len(attribute.Value) > 0xffff {
			return nil, fmt.Errorf("ice: STUN attribute %#x is too large", attribute.Type)
		}
		attributeBytes += 4 + paddedAttributeLength(len(attribute.Value))
	}
	if attributeBytes > 0xffff {
		return nil, fmt.Errorf("ice: STUN attributes are too large: %d", attributeBytes)
	}
	packet := make([]byte, 20+attributeBytes)
	binary.BigEndian.PutUint16(packet[0:2], m.Type)
	binary.BigEndian.PutUint16(packet[2:4], uint16(attributeBytes))
	binary.BigEndian.PutUint32(packet[4:8], stunMagicCookie)
	copy(packet[8:20], m.TransactionID[:])

	offset := 20
	for _, attribute := range m.Attributes {
		binary.BigEndian.PutUint16(packet[offset:offset+2], attribute.Type)
		binary.BigEndian.PutUint16(packet[offset+2:offset+4], uint16(len(attribute.Value)))
		copy(packet[offset+4:offset+4+len(attribute.Value)], attribute.Value)
		padding := paddedAttributeLength(len(attribute.Value)) - len(attribute.Value)
		for i := 0; i < padding; i++ {
			packet[offset+4+len(attribute.Value)+i] = 0
		}
		offset += 4 + paddedAttributeLength(len(attribute.Value))
	}
	return packet, nil
}

// ParseSTUNMessage parses and validates a STUN message. Unknown attributes are
// ignored and padded TLV boundaries are enforced.
func ParseSTUNMessage(data []byte) (*STUNMessage, error) {
	if len(data) < 20 {
		return nil, fmt.Errorf("%w: packet is shorter than 20 bytes", ErrInvalidSTUN)
	}
	if binary.BigEndian.Uint32(data[4:8]) != stunMagicCookie {
		return nil, fmt.Errorf("%w: bad magic cookie", ErrInvalidSTUN)
	}
	messageLength := int(binary.BigEndian.Uint16(data[2:4]))
	if len(data) < 20+messageLength {
		return nil, fmt.Errorf("%w: declared length %d exceeds packet %d", ErrInvalidSTUN, messageLength, len(data)-20)
	}
	message := &STUNMessage{
		Type:          binary.BigEndian.Uint16(data[0:2]),
		TransactionID: [12]byte{},
	}
	copy(message.TransactionID[:], data[8:20])

	offset := 20
	end := 20 + messageLength
	for offset+4 <= end {
		attributeType := binary.BigEndian.Uint16(data[offset : offset+2])
		valueLength := int(binary.BigEndian.Uint16(data[offset+2 : offset+4]))
		valueStart := offset + 4
		paddedLength := paddedAttributeLength(valueLength)
		if valueStart+valueLength > end || valueStart+paddedLength > end {
			return nil, fmt.Errorf("%w: truncated attribute %#x", ErrInvalidSTUN, attributeType)
		}
		value := make([]byte, valueLength)
		copy(value, data[valueStart:valueStart+valueLength])
		message.Attributes = append(message.Attributes, Attribute{Type: attributeType, Value: value})
		offset = valueStart + paddedLength
	}
	if offset != end {
		return nil, fmt.Errorf("%w: trailing attribute padding", ErrInvalidSTUN)
	}
	return message, nil
}

func paddedAttributeLength(valueLength int) int {
	return (valueLength + 3) &^ 3
}

func encodeXORMappedAddress(endpoint Endpoint, transactionID [12]byte) ([]byte, error) {
	ip := net.ParseIP(endpoint.Address).To4()
	if ip == nil {
		ip = net.ParseIP(endpoint.Address)
		if ip == nil {
			return nil, fmt.Errorf("ice: invalid mapped address %q", endpoint.Address)
		}
		value := make([]byte, 20)
		value[1] = 0x02
		port := uint16(endpoint.Port) ^ uint16(stunMagicCookie>>16)
		binary.BigEndian.PutUint16(value[2:4], port)
		xorKey := make([]byte, 16)
		binary.BigEndian.PutUint32(xorKey[0:4], stunMagicCookie)
		copy(xorKey[4:16], transactionID[:])
		copy(value[4:20], ip.To16())
		for i := 4; i < 20; i++ {
			value[i] ^= xorKey[i-4]
		}
		return value, nil
	}
	value := make([]byte, 8)
	value[1] = 0x01
	port := uint16(endpoint.Port) ^ uint16(stunMagicCookie>>16)
	binary.BigEndian.PutUint16(value[2:4], port)
	binary.BigEndian.PutUint32(value[4:8], binary.BigEndian.Uint32(ip.To4())^stunMagicCookie)
	return value, nil
}

func decodeAddressAttribute(value []byte, xor bool, transactionID [12]byte) (Endpoint, bool) {
	if len(value) < 4 {
		return Endpoint{}, false
	}
	family := value[1]
	port := binary.BigEndian.Uint16(value[2:4])
	if xor {
		port ^= uint16(stunMagicCookie >> 16)
	}
	switch family {
	case 0x01:
		if len(value) < 8 {
			return Endpoint{}, false
		}
		address := net.IPv4(value[4], value[5], value[6], value[7])
		if xor {
			raw := binary.BigEndian.Uint32(value[4:8]) ^ stunMagicCookie
			address = net.IPv4(byte(raw>>24), byte(raw>>16), byte(raw>>8), byte(raw))
		}
		return Endpoint{Network: "udp", Address: address.String(), Port: int(port)}, true
	case 0x02:
		if len(value) < 20 {
			return Endpoint{}, false
		}
		raw := make(net.IP, 16)
		copy(raw, value[4:20])
		if xor {
			xorKey := make([]byte, 16)
			binary.BigEndian.PutUint32(xorKey[0:4], stunMagicCookie)
			copy(xorKey[4:16], transactionID[:])
			for i := range raw {
				raw[i] ^= xorKey[i]
			}
		}
		return Endpoint{Network: "udp", Address: net.IP(raw).String(), Port: int(port)}, true
	default:
		return Endpoint{}, false
	}
}
