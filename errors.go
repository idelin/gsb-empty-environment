package qos2

import "errors"

var (
	// ErrInvalidQoS is returned when an application message uses a QoS level
	// outside 0..2.
	ErrInvalidQoS = errors.New("qos2: invalid QoS level")

	// ErrInvalidPacketID is returned for a control packet that requires a
	// non-zero Packet Identifier but carries zero.
	ErrInvalidPacketID = errors.New("qos2: invalid packet identifier")

	// ErrPacketIDExhausted is returned when all 65535 packet identifiers are
	// already in use.
	ErrPacketIDExhausted = errors.New("qos2: packet identifier space exhausted")

	// ErrInvalidReceiveMaximum is returned when a Receive Maximum of zero is
	// supplied explicitly. Zero is a protocol error in MQTT 5.0.
	ErrInvalidReceiveMaximum = errors.New("qos2: receive maximum must be between 1 and 65535")

	// ErrReceiveMaximumExceeded is returned when a peer exceeds the local
	// inbound Receive Maximum.
	ErrReceiveMaximumExceeded = errors.New("qos2: receive maximum exceeded")

	// ErrInvalidOutboundState is returned when a PUBACK/PUBREC/PUBCOMP arrives
	// for a packet identifier in a state that cannot accept it.
	ErrInvalidOutboundState = errors.New("qos2: acknowledgement does not match outbound state")

	// ErrUnsupportedPacket is returned when Session.Handle receives a packet
	// type that is not part of the QoS 1/2 handshake or DISCONNECT.
	ErrUnsupportedPacket = errors.New("qos2: unsupported packet type")

	// ErrInvalidSnapshot is returned when persisted state is malformed.
	ErrInvalidSnapshot = errors.New("qos2: invalid session snapshot")
)
