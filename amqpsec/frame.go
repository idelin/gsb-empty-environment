// Package amqpsec implements a strict AMQP 0-9-1 raw frame parser and a
// per-channel anti-smuggling state machine for a financial message-bus
// security proxy. It uses only the Go standard library and is designed to
// be embedded in the TCP byte-stream processing layer of a proxy.
package amqpsec

// AMQP 0-9-1 frame types.
const (
	FrameMethod    byte = 1
	FrameHeader    byte = 2
	FrameBody      byte = 3
	FrameHeartbeat byte = 8
)

// FrameEnd is the mandatory frame-end octet terminating every AMQP frame.
const FrameEnd byte = 0xCE

// ProtocolHeader is the only acceptable AMQP 0-9-1 protocol greeting:
// "AMQP\x00\x00\x09\x01".
var ProtocolHeader = []byte{'A', 'M', 'Q', 'P', 0x00, 0x00, 0x09, 0x01}

const (
	frameHeaderSize = 7 // type(1) + channel(2) + size(4)
	frameOverhead   = frameHeaderSize + 1
)

// AMQP 0-9-1 class and method identifiers relevant to the state machine.
const (
	classBasic   uint16 = 60
	classChannel uint16 = 20
)

const (
	methodChannelOpen    uint16 = 10
	methodChannelClose   uint16 = 40
	methodChannelCloseOk uint16 = 41
)

// Content-bearing methods of the basic class: basic.publish,
// basic.return, basic.deliver and basic.get-ok.
const (
	methodBasicPublish uint16 = 40
	methodBasicReturn  uint16 = 50
	methodBasicDeliver uint16 = 60
	methodBasicGetOk   uint16 = 71
)

func isContentMethod(classID, methodID uint16) bool {
	if classID != classBasic {
		return false
	}
	switch methodID {
	case methodBasicPublish, methodBasicReturn, methodBasicDeliver, methodBasicGetOk:
		return true
	}
	return false
}

// Frame is a single decoded AMQP 0-9-1 frame. Payload is a copy owned by
// the caller and excludes the 7-octet header and the frame-end octet.
type Frame struct {
	Type    byte
	Channel uint16
	Payload []byte
}

// Message is a fully reassembled content message: the content-bearing
// method frame, the content header frame and the exact declared body.
type Message struct {
	Channel uint16
	Method  Frame
	Header  Frame
	Body    []byte
}

// Event is produced for every accepted frame. Message is non-nil only on
// the frame that completes a content message (the final body frame, or
// the header frame when the declared body-size is zero).
type Event struct {
	Frame   Frame
	Message *Message
}

// Config carries the connection-negotiated limits the proxy enforces.
type Config struct {
	// FrameMax is the negotiated frame-max: the maximum total frame size
	// including the 7-octet header and the frame-end octet. Zero means
	// no limit, per the AMQP 0-9-1 specification.
	FrameMax uint32
	// ChannelMax is the negotiated channel-max. Zero means no limit,
	// i.e. the full 16-bit channel number space (65535).
	ChannelMax uint16
}

func (c Config) effectiveChannelMax() uint16 {
	if c.ChannelMax == 0 {
		return 0xFFFF
	}
	return c.ChannelMax
}
