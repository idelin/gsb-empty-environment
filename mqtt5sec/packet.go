package mqtt5sec

import (
	"errors"
	"fmt"
	"unicode/utf8"
)

// MQTT 5.0 control packet types (fixed-header high nibble).
const (
	TypeReserved   byte = 0
	TypeConnect    byte = 1
	TypeConnack    byte = 2
	TypePublish    byte = 3
	TypePuback     byte = 4
	TypePubrec     byte = 5
	TypePubrel     byte = 6
	TypePubcomp    byte = 7
	TypeSubscribe  byte = 8
	TypeSuback     byte = 9
	TypeUnsub      byte = 10
	TypeUnsuback   byte = 11
	TypePingreq    byte = 12
	TypePingresp   byte = 13
	TypeDisconnect byte = 14
	TypeAuth       byte = 15
)

// Reason codes used on AUTH packets (MQTT 5.0 section 3.15).
const (
	ReasonSuccess        byte = 0x00
	ReasonContinueAuth   byte = 0x18
	ReasonReAuthenticate byte = 0x19
	ReasonProtocolError  byte = 0x82
	ReasonNotAuthorized  byte = 0x87
	ReasonBadAuthMethod  byte = 0x8c
)

var (
	// ErrMalformedPacket is the base error for any spec-violating encoding.
	ErrMalformedPacket = errors.New("mqtt5sec: malformed packet")
	// ErrRemainingLengthMismatch means body bytes remain or are missing.
	ErrRemainingLengthMismatch = errors.New("mqtt5sec: remaining length mismatch")
	// ErrUnsupportedPacketType is returned for packet types outside the
	// CONNECT/AUTH/PUBLISH/SUBSCRIBE set this decoder implements.
	ErrUnsupportedPacketType = errors.New("mqtt5sec: unsupported control packet type")
	// ErrReservedPacketType rejects type zero.
	ErrReservedPacketType = errors.New("mqtt5sec: reserved control packet type")
	// ErrInvalidUTF8String marks a string that is not UTF-8 or contains NUL.
	ErrInvalidUTF8String = errors.New("mqtt5sec: invalid UTF-8 string")
)

func malformed(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrMalformedPacket, fmt.Sprintf(format, args...))
}

// Packet is the decoded representation of a supported MQTT 5.0 packet.
// Exactly one typed payload pointer is populated according to Type.
type Packet struct {
	Type        byte
	Flags       byte // fixed-header low nibble
	TotalLength int  // total wire bytes consumed (fixed header + body)

	Connect   *ConnectPacket
	Auth      *AuthPacket
	Publish   *PublishPacket
	Subscribe *SubscribePacket
}

// ConnectPacket mirrors an MQTT 5.0 CONNECT packet (section 3.1).
type ConnectPacket struct {
	ProtocolName    string // always "MQTT"
	ProtocolVersion byte   // always 5
	CleanStart      bool
	WillFlag        bool
	WillQoS         byte
	WillRetain      bool
	PasswordFlag    bool
	UserNameFlag    bool
	KeepAlive       uint16
	Properties      *Properties

	ClientID       string
	WillProperties *Properties
	WillTopic      string
	WillPayload    []byte
	Username       string
	Password       []byte
}

// AuthPacket mirrors an MQTT 5.0 AUTH packet (section 3.15).
type AuthPacket struct {
	ReasonCode byte
	Properties *Properties
}

// PublishPacket mirrors an MQTT 5.0 PUBLISH packet (section 3.3).
type PublishPacket struct {
	Dup        bool
	QoS        byte
	Retain     bool
	TopicName  string
	PacketID   uint16 // zero when QoS == 0
	Properties *Properties
	Payload    []byte
}

// SubscribePacket mirrors an MQTT 5.0 SUBSCRIBE packet (section 3.8).
type SubscribePacket struct {
	PacketID      uint16
	Properties    *Properties
	Subscriptions []Subscription
}

// Subscription is one topic-filter/options pair inside a SUBSCRIBE packet.
type Subscription struct {
	TopicFilter       string
	QoS               byte
	NoLocal           bool
	RetainAsPublished bool
	RetainHandling    byte
}

// reader is a bounds-checked cursor over the packet body.
type reader struct {
	b   []byte
	pos int
}

func (r *reader) remaining() int { return len(r.b) - r.pos }

func (r *reader) readByte() (byte, error) {
	if r.pos >= len(r.b) {
		return 0, malformed("unexpected end of packet")
	}
	v := r.b[r.pos]
	r.pos++
	return v, nil
}

func (r *reader) readUint16() (uint16, error) {
	if r.remaining() < 2 {
		return 0, malformed("uint16 crosses packet boundary")
	}
	v := uint16(r.b[r.pos])<<8 | uint16(r.b[r.pos+1])
	r.pos += 2
	return v, nil
}

func (r *reader) readBytes(n int) ([]byte, error) {
	if n < 0 || r.remaining() < n {
		return nil, malformed("length-prefixed field crosses packet boundary")
	}
	v := r.b[r.pos : r.pos+n]
	r.pos += n
	return v, nil
}

func (r *reader) readBinary() ([]byte, error) {
	n, err := r.readUint16()
	if err != nil {
		return nil, err
	}
	return r.readBytes(int(n))
}

func (r *reader) readString() (string, error) {
	raw, err := r.readBinary()
	if err != nil {
		return "", err
	}
	if !validMqttString(raw) {
		return "", ErrInvalidUTF8String
	}
	return string(raw), nil
}

// validMqttString enforces UTF-8 and forbids U+0000 (MQTT 5.0 section 1.5.4).
func validMqttString(b []byte) bool {
	if !utf8.Valid(b) {
		return false
	}
	for _, c := range b {
		if c == 0 {
			return false
		}
	}
	return true
}

// Decode parses a complete MQTT 5.0 packet from wire. It returns the decoded
// packet and the number of bytes consumed. Partial input yields an error.
func Decode(wire []byte) (*Packet, int, error) {
	if len(wire) < 2 {
		return nil, 0, malformed("packet shorter than fixed header")
	}
	pktType := wire[0] >> 4
	flags := wire[0] & 0x0f

	remaining, vbiLen, err := DecodeVarInt(wire[1:])
	if err != nil {
		return nil, 0, err
	}
	headerLen := 1 + vbiLen
	if uint32(len(wire)-headerLen) < remaining {
		return nil, 0, malformed("declared remaining length %d exceeds available %d bytes",
			remaining, len(wire)-headerLen)
	}
	body := wire[headerLen : headerLen+int(remaining)]

	p := &Packet{Type: pktType, Flags: flags, TotalLength: headerLen + int(remaining)}

	switch pktType {
	case TypeReserved:
		return nil, 0, ErrReservedPacketType
	case TypeConnect:
		err = p.decodeConnect(body, flags)
	case TypeAuth:
		err = p.decodeAuth(body, flags)
	case TypePublish:
		err = p.decodePublish(body, flags)
	case TypeSubscribe:
		err = p.decodeSubscribe(body, flags)
	default:
		return nil, 0, fmt.Errorf("%w: type %d", ErrUnsupportedPacketType, pktType)
	}
	if err != nil {
		return nil, 0, err
	}
	return p, p.TotalLength, nil
}
