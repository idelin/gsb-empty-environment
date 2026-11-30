package qos2

// PacketType identifies an MQTT control packet. Values match the MQTT 5.0
// fixed-header packet type numbers.
type PacketType byte

const (
	CONNECT     PacketType = 1
	CONNACK     PacketType = 2
	PUBLISH     PacketType = 3
	PUBACK      PacketType = 4
	PUBREC      PacketType = 5
	PUBREL      PacketType = 6
	PUBCOMP     PacketType = 7
	SUBSCRIBE   PacketType = 8
	SUBACK      PacketType = 9
	UNSUBSCRIBE PacketType = 10
	UNSUBACK    PacketType = 11
	PINGREQ     PacketType = 12
	PINGRESP    PacketType = 13
	DISCONNECT  PacketType = 14
)

// Descriptive aliases for callers that prefer Go-style names.
const (
	PacketConnect    = CONNECT
	PacketConnack    = CONNACK
	PacketPublish    = PUBLISH
	PacketPuback     = PUBACK
	PacketPubrec     = PUBREC
	PacketPubrel     = PUBREL
	PacketPubcomp    = PUBCOMP
	PacketDisconnect = DISCONNECT
)

func (t PacketType) String() string {
	switch t {
	case CONNECT:
		return "CONNECT"
	case CONNACK:
		return "CONNACK"
	case PUBLISH:
		return "PUBLISH"
	case PUBACK:
		return "PUBACK"
	case PUBREC:
		return "PUBREC"
	case PUBREL:
		return "PUBREL"
	case PUBCOMP:
		return "PUBCOMP"
	case DISCONNECT:
		return "DISCONNECT"
	default:
		return "unknown packet type"
	}
}

// Packet is the protocol representation used by the state machine. Payload is
// only meaningful for PUBLISH. ReasonCode is only meaningful for PUBACK,
// PUBREC, PUBREL, PUBCOMP and DISCONNECT.
type Packet struct {
	Type       PacketType `json:"type"`
	PacketID   uint16     `json:"packet_id,omitempty"`
	QoS        QoS        `json:"qos,omitempty"`
	Dup        bool       `json:"dup,omitempty"`
	Retain     bool       `json:"retain,omitempty"`
	Topic      string     `json:"topic,omitempty"`
	Payload    []byte     `json:"payload,omitempty"`
	ReasonCode ReasonCode `json:"reason_code,omitempty"`
}

// NewPublishPacket builds a PUBLISH packet from an application message.
func NewPublishPacket(packetID uint16, msg Message, dup bool) Packet {
	return Packet{
		Type:     PUBLISH,
		PacketID: packetID,
		QoS:      msg.QoS,
		Dup:      dup,
		Retain:   msg.Retain,
		Topic:    msg.Topic,
		Payload:  append([]byte(nil), msg.Payload...),
	}
}

// NewAckPacket builds a PUBACK/PUBREC/PUBREL/PUBCOMP/DISCONNECT packet.
func NewAckPacket(t PacketType, packetID uint16, reason ReasonCode) Packet {
	return Packet{Type: t, PacketID: packetID, ReasonCode: reason}
}

// Message converts a PUBLISH packet into an application message.
func (p Packet) Message() Message {
	return Message{
		Topic:   p.Topic,
		Payload: append([]byte(nil), p.Payload...),
		QoS:     p.QoS,
		Retain:  p.Retain,
	}
}

// Clone returns a deep copy of the packet.
func (p Packet) Clone() Packet {
	if p.Payload != nil {
		p.Payload = append([]byte(nil), p.Payload...)
	}
	return p
}
