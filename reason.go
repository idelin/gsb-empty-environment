package qos2

// ReasonCode is an MQTT 5.0 reason code.
type ReasonCode byte

const (
	ReasonSuccess                     ReasonCode = 0x00
	ReasonNoMatchingSubscribers       ReasonCode = 0x10
	ReasonUnspecifiedError            ReasonCode = 0x80
	ReasonMalformedPacket             ReasonCode = 0x81
	ReasonProtocolError               ReasonCode = 0x82
	ReasonImplementationSpecificError ReasonCode = 0x83
	ReasonUnsupportedPacketType       ReasonCode = 0x84
	ReasonNotAuthorized               ReasonCode = 0x87
	ReasonTopicNameInvalid            ReasonCode = 0x90
	ReasonPacketIdentifierInUse       ReasonCode = 0x91
	ReasonPacketIdentifierNotFound    ReasonCode = 0x92
	ReasonReceiveMaximumExceeded      ReasonCode = 0x93
	ReasonQuotaExceeded               ReasonCode = 0x97
	ReasonPayloadFormatInvalid        ReasonCode = 0x99
)

// IsError reports whether the reason code denotes failure. MQTT 5.0 reserves
// values below 0x80 for success and values at or above 0x80 for failure.
func (r ReasonCode) IsError() bool { return r >= 0x80 }

// IsSuccess is the inverse of IsError.
func (r ReasonCode) IsSuccess() bool { return r < 0x80 }

func (r ReasonCode) String() string {
	switch r {
	case ReasonSuccess:
		return "Success"
	case ReasonNoMatchingSubscribers:
		return "No matching subscribers"
	case 0x80:
		return "Unspecified error"
	case 0x81:
		return "Malformed Packet"
	case 0x82:
		return "Protocol Error"
	case 0x83:
		return "Implementation specific error"
	case 0x84:
		return "Unsupported Packet Type"
	case 0x87:
		return "Not authorized"
	case 0x90:
		return "Topic Name invalid"
	case 0x91:
		return "Packet Identifier in use"
	case 0x92:
		return "Packet Identifier not found"
	case 0x93:
		return "Receive Maximum exceeded"
	case 0x97:
		return "Quota exceeded"
	case 0x99:
		return "Payload format invalid"
	default:
		return "Unknown reason code"
	}
}
