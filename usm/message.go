package usm

import "fmt"

// Message is a minimal SNMPv3 message with the fields needed by USM.
type Message struct {
	Version       int
	MessageID     int
	MaxSize       int
	Flags         byte
	SecurityModel int
	Security      SecurityParameters

	// PlainScopedPDU is the complete encoded ScopedPDU TLV for an unencrypted message.
	PlainScopedPDU []byte

	// EncryptedPDU is the ciphertext OCTET STRING content for an authPriv message.
	EncryptedPDU []byte
	Encrypted    bool
}

// Marshal encodes the complete SNMPv3 message. The authentication field is
// marshaled as whatever value is present; use MarshalSigned for USM signing.
func (m *Message) Marshal() ([]byte, error) {
	if m.Version == 0 {
		m.Version = 3
	}
	if m.SecurityModel == 0 {
		m.SecurityModel = USMSecurityModel
	}
	if m.MaxSize == 0 {
		m.MaxSize = 65507
	}

	securityWire, err := m.Security.EncodeWire()
	if err != nil {
		return nil, err
	}
	globalData := appendTLV(nil, 0x30,
		concatBytes(
			encodeInteger(int64(m.MessageID)),
			encodeInteger(int64(m.MaxSize)),
			encodeOctetString([]byte{m.Flags}),
			encodeInteger(int64(m.SecurityModel)),
		),
	)

	var scopedData []byte
	if m.Encrypted {
		if len(m.EncryptedPDU) == 0 {
			return nil, fmt.Errorf("%w: encrypted PDU is empty", ErrInvalidMessage)
		}
		scopedData = encodeOctetString(m.EncryptedPDU)
	} else {
		if len(m.PlainScopedPDU) == 0 {
			return nil, fmt.Errorf("%w: plain ScopedPDU is empty", ErrInvalidMessage)
		}
		scopedData = append([]byte(nil), m.PlainScopedPDU...)
	}

	messageContent := concatBytes(encodeInteger(int64(m.Version)), globalData, securityWire, scopedData)
	return appendTLV(nil, 0x30, messageContent), nil
}

// MarshalSigned places a fixed 32-octet zero authentication placeholder,
// marshals the message, computes HMAC-SHA-256 over the zero-auth bytes, and
// patches the digest back into the same wire representation.
func (m *Message) MarshalSigned(authKey []byte) ([]byte, error) {
	if len(authKey) == 0 {
		return nil, fmt.Errorf("%w: empty authentication key", ErrInvalidConfiguration)
	}
	m.Security.AuthenticationParameters = make([]byte, AuthDigestSize)
	wire, err := m.Marshal()
	if err != nil {
		return nil, err
	}
	signed, err := AuthenticateWire(wire, authKey)
	if err != nil {
		return nil, err
	}
	offset, length, err := AuthenticationValueOffset(signed)
	if err != nil {
		return nil, err
	}
	m.Security.AuthenticationParameters = append([]byte(nil), signed[offset:offset+length]...)
	return signed, nil
}

// ParseMessage decodes the outer SNMPv3 message and USM parameters.
func ParseMessage(wire []byte) (*Message, error) {
	outer, err := readBERTLV(wire, 0)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if outer.tag != 0x30 || outer.rawStart != 0 || outer.end() != len(wire) {
		return nil, fmt.Errorf("%w: expected one SNMP message SEQUENCE", ErrInvalidMessage)
	}

	outerChildren, err := berChildren(wire, outer)
	if err != nil {
		return nil, fmt.Errorf("%w: %v", ErrInvalidMessage, err)
	}
	if len(outerChildren) != 4 {
		return nil, fmt.Errorf("%w: expected version, global data, security parameters and PDU", ErrInvalidMessage)
	}

	version, err := decodeInteger(wire[outerChildren[0].contentStart:outerChildren[0].end()])
	if err != nil {
		return nil, fmt.Errorf("%w: bad version: %v", ErrInvalidMessage, err)
	}

	globalParent := outerChildren[1]
	if globalParent.tag != 0x30 {
		return nil, fmt.Errorf("%w: global data is not SEQUENCE", ErrInvalidMessage)
	}
	globalChildren, err := berChildren(wire, globalParent)
	if err != nil {
		return nil, fmt.Errorf("%w: bad global data: %v", ErrInvalidMessage, err)
	}
	if len(globalChildren) != 4 {
		return nil, fmt.Errorf("%w: global data has %d fields", ErrInvalidMessage, len(globalChildren))
	}

	messageID, err := decodeInteger(wire[globalChildren[0].contentStart:globalChildren[0].end()])
	if err != nil {
		return nil, fmt.Errorf("%w: bad msgID: %v", ErrInvalidMessage, err)
	}
	maxSize, err := decodeInteger(wire[globalChildren[1].contentStart:globalChildren[1].end()])
	if err != nil {
		return nil, fmt.Errorf("%w: bad msgMaxSize: %v", ErrInvalidMessage, err)
	}
	flagsContent := wire[globalChildren[2].contentStart:globalChildren[2].end()]
	if globalChildren[2].tag != 0x04 || len(flagsContent) != 1 {
		return nil, fmt.Errorf("%w: msgFlags must be one OCTET STRING octet", ErrInvalidMessage)
	}
	securityModel, err := decodeInteger(wire[globalChildren[3].contentStart:globalChildren[3].end()])
	if err != nil {
		return nil, fmt.Errorf("%w: bad security model: %v", ErrInvalidMessage, err)
	}
	if securityModel != USMSecurityModel {
		return nil, fmt.Errorf("%w: unsupported security model %d", ErrInvalidMessage, securityModel)
	}

	securityContent := wire[outerChildren[2].contentStart:outerChildren[2].end()]
	security, err := ParseSecurityParameters(securityContent)
	if err != nil {
		return nil, err
	}

	dataChild := outerChildren[3]
	message := &Message{
		Version:       int(version),
		MessageID:     int(messageID),
		MaxSize:       int(maxSize),
		Flags:         flagsContent[0],
		SecurityModel: int(securityModel),
		Security:      security,
	}
	switch dataChild.tag {
	case 0x04:
		message.Encrypted = true
		message.EncryptedPDU = append([]byte(nil), wire[dataChild.contentStart:dataChild.end()]...)
	case 0x30:
		message.PlainScopedPDU = append([]byte(nil), wire[dataChild.rawStart:dataChild.end()]...)
	default:
		return nil, fmt.Errorf("%w: unsupported scoped PDU tag 0x%02x", ErrInvalidMessage, dataChild.tag)
	}
	return message, nil
}
