// Package mqttqos re-exports the qos2 package under a descriptive import
// path. It is a compatibility facade; the implementation lives in the module
// root package.
package mqttqos

import q "prescreen.local/ps-ab5ed0ceb6"

type (
	Config            = q.Config
	Options           = q.Options
	InboundRecord     = q.InboundRecord
	Message           = q.Message
	OutboundRecord    = q.OutboundRecord
	OutboundState     = q.OutboundState
	Packet            = q.Packet
	PacketIDPool      = q.PacketIDPool
	PacketIDPoolState = q.PacketIDPoolState
	PacketType        = q.PacketType
	QoS               = q.QoS
	ReasonCode        = q.ReasonCode
	Receiver          = q.Receiver
	ReceiverState     = q.ReceiverState
	Result            = q.Result
	Sender            = q.Sender
	SenderState       = q.SenderState
	Session           = q.Session
	SessionState      = q.SessionState
	State             = q.State
)

const (
	MinPacketID           = q.MinPacketID
	MaxPacketID           = q.MaxPacketID
	DefaultReceiveMaximum = q.DefaultReceiveMaximum
	StateVersion          = q.StateVersion
)

const (
	QoS0 = q.QoS0
	QoS1 = q.QoS1
	QoS2 = q.QoS2
)

const (
	ReasonSuccess                     = q.ReasonSuccess
	ReasonNoMatchingSubscribers       = q.ReasonNoMatchingSubscribers
	ReasonUnspecifiedError            = q.ReasonUnspecifiedError
	ReasonMalformedPacket             = q.ReasonMalformedPacket
	ReasonProtocolError               = q.ReasonProtocolError
	ReasonImplementationSpecificError = q.ReasonImplementationSpecificError
	ReasonUnsupportedPacketType       = q.ReasonUnsupportedPacketType
	ReasonNotAuthorized               = q.ReasonNotAuthorized
	ReasonTopicNameInvalid            = q.ReasonTopicNameInvalid
	ReasonPacketIdentifierInUse       = q.ReasonPacketIdentifierInUse
	ReasonPacketIdentifierNotFound    = q.ReasonPacketIdentifierNotFound
	ReasonReceiveMaximumExceeded      = q.ReasonReceiveMaximumExceeded
	ReasonQuotaExceeded               = q.ReasonQuotaExceeded
	ReasonPayloadFormatInvalid        = q.ReasonPayloadFormatInvalid
)

const (
	CONNECT     = q.CONNECT
	CONNACK     = q.CONNACK
	PUBLISH     = q.PUBLISH
	PUBACK      = q.PUBACK
	PUBREC      = q.PUBREC
	PUBREL      = q.PUBREL
	PUBCOMP     = q.PUBCOMP
	SUBSCRIBE   = q.SUBSCRIBE
	SUBACK      = q.SUBACK
	UNSUBSCRIBE = q.UNSUBSCRIBE
	UNSUBACK    = q.UNSUBACK
	PINGREQ     = q.PINGREQ
	PINGRESP    = q.PINGRESP
	DISCONNECT  = q.DISCONNECT
)

const (
	PacketConnect    = q.PacketConnect
	PacketConnack    = q.PacketConnack
	PacketPublish    = q.PacketPublish
	PacketPuback     = q.PacketPuback
	PacketPubrec     = q.PacketPubrec
	PacketPubrel     = q.PacketPubrel
	PacketPubcomp    = q.PacketPubcomp
	PacketDisconnect = q.PacketDisconnect
)

const (
	OutboundQueued          = q.OutboundQueued
	OutboundAwaitingPUBACK  = q.OutboundAwaitingPUBACK
	OutboundAwaitingPUBREC  = q.OutboundAwaitingPUBREC
	OutboundAwaitingPUBCOMP = q.OutboundAwaitingPUBCOMP
	StateQueued             = q.StateQueued
	StateAwaitingPUBACK     = q.StateAwaitingPUBACK
	StateAwaitingPUBREC     = q.StateAwaitingPUBREC
	StateAwaitingPUBCOMP    = q.StateAwaitingPUBCOMP
)

var (
	ErrInvalidQoS             = q.ErrInvalidQoS
	ErrInvalidPacketID        = q.ErrInvalidPacketID
	ErrPacketIDExhausted      = q.ErrPacketIDExhausted
	ErrInvalidReceiveMaximum  = q.ErrInvalidReceiveMaximum
	ErrReceiveMaximumExceeded = q.ErrReceiveMaximumExceeded
	ErrInvalidOutboundState   = q.ErrInvalidOutboundState
	ErrUnsupportedPacket      = q.ErrUnsupportedPacket
	ErrInvalidSnapshot        = q.ErrInvalidSnapshot
)

var (
	New              = q.New
	NewSession       = q.NewSession
	NewSender        = q.NewSender
	NewReceiver      = q.NewReceiver
	NewPacketIDPool  = q.NewPacketIDPool
	NewAckPacket     = q.NewAckPacket
	NewPublishPacket = q.NewPublishPacket
)
