// Package http2 implements the connection- and stream-level state machine of
// RFC 9113 without performing HPACK decoding.
//
// Frames are supplied as already parsed headers and field-block fragments.
// The package validates stream state, stream identifier sequencing, header
// block atomicity, flow-control windows, and graceful GOAWAY draining. An
// application is responsible for decoding or encoding the actual header
// field blocks.
package http2

import (
	"encoding/binary"
	"fmt"
)

// FrameType is the 8-bit HTTP/2 frame type.
type FrameType uint8

// HTTP/2 frame types defined by RFC 9113.
const (
	FrameData         FrameType = 0x0
	FrameHeaders      FrameType = 0x1
	FramePriority     FrameType = 0x2
	FrameRSTStream    FrameType = 0x3
	FrameSettings     FrameType = 0x4
	FramePushPromise  FrameType = 0x5
	FramePing         FrameType = 0x6
	FrameGoAway       FrameType = 0x7
	FrameWindowUpdate FrameType = 0x8
	FrameContinuation FrameType = 0x9
)

func (t FrameType) String() string {
	switch t {
	case FrameData:
		return "DATA"
	case FrameHeaders:
		return "HEADERS"
	case FramePriority:
		return "PRIORITY"
	case FrameRSTStream:
		return "RST_STREAM"
	case FrameSettings:
		return "SETTINGS"
	case FramePushPromise:
		return "PUSH_PROMISE"
	case FramePing:
		return "PING"
	case FrameGoAway:
		return "GOAWAY"
	case FrameWindowUpdate:
		return "WINDOW_UPDATE"
	case FrameContinuation:
		return "CONTINUATION"
	default:
		return fmt.Sprintf("UNKNOWN_FRAME(0x%x)", uint8(t))
	}
}

// Common aliases for callers that prefer names without the Frame prefix.
const (
	DataFrame         = FrameData
	HeadersFrame      = FrameHeaders
	PriorityFrame     = FramePriority
	RSTStreamFrame    = FrameRSTStream
	SettingsFrame     = FrameSettings
	PushPromiseFrame  = FramePushPromise
	PingFrame         = FramePing
	GoAwayFrame       = FrameGoAway
	WindowUpdateFrame = FrameWindowUpdate
	ContinuationFrame = FrameContinuation
)

// Flags is the 8-bit HTTP/2 frame flags field.
type Flags uint8

// HTTP/2 frame flags. The ACK and END_STREAM flags share the same bit because
// their meaning depends on the frame type.
const (
	FlagEndStream  Flags = 0x1
	FlagAck        Flags = 0x1
	FlagEndHeaders Flags = 0x4
	FlagPadded     Flags = 0x8
	FlagPriority   Flags = 0x20
)

// Aliases using the conventional "Flag" suffix.
const (
	EndStreamFlag  = FlagEndStream
	AckFlag        = FlagAck
	EndHeadersFlag = FlagEndHeaders
	PaddedFlag     = FlagPadded
	PriorityFlag   = FlagPriority
)

// Has reports whether all bits in want are present.
func (f Flags) Has(want Flags) bool {
	return f&want == want
}

// ErrorCode is an HTTP/2 error code.
type ErrorCode uint32

// HTTP/2 error codes defined by RFC 9113.
const (
	ErrCodeNoError            ErrorCode = 0x0
	ErrCodeProtocol           ErrorCode = 0x1
	ErrCodeInternal           ErrorCode = 0x2
	ErrCodeFlowControl        ErrorCode = 0x3
	ErrCodeSettingsTimeout    ErrorCode = 0x4
	ErrCodeStreamClosed       ErrorCode = 0x5
	ErrCodeFrameSize          ErrorCode = 0x6
	ErrCodeRefusedStream      ErrorCode = 0x7
	ErrCodeCancel             ErrorCode = 0x8
	ErrCodeCompression        ErrorCode = 0x9
	ErrCodeConnect            ErrorCode = 0xa
	ErrCodeEnhanceYourCalm    ErrorCode = 0xb
	ErrCodeInadequateSecurity ErrorCode = 0xc
	ErrCodeHTTP11Required     ErrorCode = 0xd
)

var errorCodeNames = map[ErrorCode]string{
	ErrCodeNoError:            "NO_ERROR",
	ErrCodeProtocol:           "PROTOCOL_ERROR",
	ErrCodeInternal:           "INTERNAL_ERROR",
	ErrCodeFlowControl:        "FLOW_CONTROL_ERROR",
	ErrCodeSettingsTimeout:    "SETTINGS_TIMEOUT",
	ErrCodeStreamClosed:       "STREAM_CLOSED",
	ErrCodeFrameSize:          "FRAME_SIZE_ERROR",
	ErrCodeRefusedStream:      "REFUSED_STREAM",
	ErrCodeCancel:             "CANCEL",
	ErrCodeCompression:        "COMPRESSION_ERROR",
	ErrCodeConnect:            "CONNECT_ERROR",
	ErrCodeEnhanceYourCalm:    "ENHANCE_YOUR_CALM",
	ErrCodeInadequateSecurity: "INADEQUATE_SECURITY",
	ErrCodeHTTP11Required:     "HTTP_1_1_REQUIRED",
}

func (c ErrorCode) String() string {
	if name, ok := errorCodeNames[c]; ok {
		return name
	}
	return fmt.Sprintf("UNKNOWN_ERROR(0x%x)", uint32(c))
}

// SettingID is an HTTP/2 setting identifier.
type SettingID uint16

// HTTP/2 setting identifiers defined by RFC 9113.
const (
	SettingHeaderTableSize      SettingID = 0x1
	SettingEnablePush           SettingID = 0x2
	SettingMaxConcurrentStreams SettingID = 0x3
	SettingInitialWindowSize    SettingID = 0x4
	SettingMaxFrameSize         SettingID = 0x5
	SettingMaxHeaderListSize    SettingID = 0x6
	SettingEnableConnect        SettingID = 0x8
	SettingNoRFC7540Priority    SettingID = 0x9
)

// Setting is one identifier/value pair from a SETTINGS frame.
type Setting struct {
	ID    SettingID
	Value uint32
}

// FrameHeader is the parsed common header of an HTTP/2 frame.
//
// Length is optional for Frame values passed to Conn.ProcessFrame. When it is
// non-zero it is retained for callers but frame payload lengths are validated
// by the caller's parser.
type FrameHeader struct {
	Length   uint32
	Type     FrameType
	Flags    Flags
	StreamID uint32
}

// Frame is a structured HTTP/2 frame. Payload fields are interpreted
// according to Type.
//
// Header block fragments for HEADERS, PUSH_PROMISE, and CONTINUATION are
// passed in HeaderBlockFragment. DATA uses Data. Payload is accepted as a
// fallback for Data/HeaderBlockFragment and for connection-level debug data
// where noted.
type Frame struct {
	Length   uint32
	Type     FrameType
	Flags    Flags
	StreamID uint32

	// Data is the DATA payload (excluding any padding).
	Data []byte
	// Payload is a generic fallback for Data or HeaderBlockFragment.
	Payload []byte
	// HeaderBlockFragment is a fragment of an HPACK header block. It is not
	// decoded by this package.
	HeaderBlockFragment []byte

	// Priority fields for PRIORITY and HEADERS frames.
	Exclusive        bool
	StreamDependency uint32
	Weight           uint8

	// PromisedStreamID is used by PUSH_PROMISE.
	PromisedStreamID uint32

	// Settings contains structured SETTINGS values.
	Settings []Setting

	// WindowIncrement is used by WINDOW_UPDATE.
	WindowIncrement uint32

	// ErrorCode is used by RST_STREAM and GOAWAY.
	ErrorCode ErrorCode
	// LastStreamID is used by GOAWAY.
	LastStreamID uint32
	// DebugData is optional GOAWAY debug data.
	DebugData []byte
	// PingData is optional PING opaque data.
	PingData []byte
}

// Header returns the frame's common header.
func (f Frame) Header() FrameHeader {
	return FrameHeader{
		Length:   f.Length,
		Type:     f.Type,
		Flags:    f.Flags,
		StreamID: f.StreamID,
	}
}

func (f Frame) dataPayload() []byte {
	if f.Data != nil {
		return f.Data
	}
	return f.Payload
}

func (f Frame) headerBlockFragment() []byte {
	if f.HeaderBlockFragment != nil {
		return f.HeaderBlockFragment
	}
	return f.Payload
}

func (f Frame) windowIncrement() uint32 {
	if f.WindowIncrement != 0 {
		return f.WindowIncrement
	}
	if len(f.Payload) == 4 {
		return binary.BigEndian.Uint32(f.Payload)
	}
	return 0
}

// DataF is shorthand for a DATA frame.
func DataF(streamID uint32, flags Flags, data []byte) Frame {
	return Frame{Type: FrameData, Flags: flags, StreamID: streamID, Data: data}
}

// HeadersF creates a frame containing a HEADERS header-block fragment.
func HeadersF(streamID uint32, flags Flags, fragment []byte) Frame {
	return Frame{
		Type:                FrameHeaders,
		Flags:               flags,
		StreamID:            streamID,
		HeaderBlockFragment: fragment,
	}
}

// ContinuationF creates a CONTINUATION frame.
func ContinuationF(streamID uint32, endHeaders bool, fragment []byte) Frame {
	var flags Flags
	if endHeaders {
		flags |= FlagEndHeaders
	}
	return Frame{
		Type:                FrameContinuation,
		Flags:               flags,
		StreamID:            streamID,
		HeaderBlockFragment: fragment,
	}
}

// SettingsF creates a SETTINGS frame.
func SettingsF(settings ...Setting) Frame {
	return Frame{Type: FrameSettings, Settings: settings}
}

// SettingsAckF creates a SETTINGS acknowledgement.
func SettingsAckF() Frame {
	return Frame{Type: FrameSettings, Flags: FlagAck}
}

// PingF creates a PING frame.
func PingF(ack bool, opaque []byte) Frame {
	var flags Flags
	if ack {
		flags |= FlagAck
	}
	return Frame{Type: FramePing, Flags: flags, PingData: opaque}
}

// RSTStreamF creates a RST_STREAM frame.
func RSTStreamF(streamID uint32, code ErrorCode) Frame {
	return Frame{Type: FrameRSTStream, StreamID: streamID, ErrorCode: code}
}

// PushPromiseF creates a PUSH_PROMISE frame.
func PushPromiseF(streamID, promisedStreamID uint32, endHeaders bool, fragment []byte) Frame {
	var flags Flags
	if endHeaders {
		flags |= FlagEndHeaders
	}
	return Frame{
		Type:                FramePushPromise,
		Flags:               flags,
		StreamID:            streamID,
		PromisedStreamID:    promisedStreamID,
		HeaderBlockFragment: fragment,
	}
}

// GoAwayF creates a GOAWAY frame.
func GoAwayF(lastStreamID uint32, code ErrorCode, debug []byte) Frame {
	return Frame{
		Type:         FrameGoAway,
		LastStreamID: lastStreamID,
		ErrorCode:    code,
		DebugData:    debug,
	}
}

// WindowUpdateF creates a WINDOW_UPDATE frame. A streamID of zero updates the
// connection window.
func WindowUpdateF(streamID, increment uint32) Frame {
	return Frame{
		Type:            FrameWindowUpdate,
		StreamID:        streamID,
		WindowIncrement: increment,
	}
}

// PriorityF creates a PRIORITY frame.
func PriorityF(streamID, dependency uint32, weight uint8, exclusive bool) Frame {
	return Frame{
		Type:             FramePriority,
		StreamID:         streamID,
		StreamDependency: dependency,
		Weight:           weight,
		Exclusive:        exclusive,
	}
}

// NewDataFrame is an alias for DataF.
func NewDataFrame(streamID uint32, flags Flags, data []byte) Frame {
	return DataF(streamID, flags, data)
}

// NewHeadersFrame is an alias for HeadersF.
func NewHeadersFrame(streamID uint32, flags Flags, fragment []byte) Frame {
	return HeadersF(streamID, flags, fragment)
}

// NewContinuationFrame is an alias for ContinuationF.
func NewContinuationFrame(streamID uint32, endHeaders bool, fragment []byte) Frame {
	return ContinuationF(streamID, endHeaders, fragment)
}

// NewSettingsFrame is an alias for SettingsF.
func NewSettingsFrame(settings ...Setting) Frame {
	return SettingsF(settings...)
}

// NewSettingsAckFrame is an alias for SettingsAckF.
func NewSettingsAckFrame() Frame {
	return SettingsAckF()
}

// NewPingFrame is an alias for PingF.
func NewPingFrame(ack bool, opaque []byte) Frame {
	return PingF(ack, opaque)
}

// NewRSTStreamFrame is an alias for RSTStreamF.
func NewRSTStreamFrame(streamID uint32, code ErrorCode) Frame {
	return RSTStreamF(streamID, code)
}

// NewPushPromiseFrame is an alias for PushPromiseF.
func NewPushPromiseFrame(streamID, promisedStreamID uint32, endHeaders bool, fragment []byte) Frame {
	return PushPromiseF(streamID, promisedStreamID, endHeaders, fragment)
}

// NewGoAwayFrame is an alias for GoAwayF.
func NewGoAwayFrame(lastStreamID uint32, code ErrorCode, debug []byte) Frame {
	return GoAwayF(lastStreamID, code, debug)
}

// NewWindowUpdateFrame is an alias for WindowUpdateF.
func NewWindowUpdateFrame(streamID, increment uint32) Frame {
	return WindowUpdateF(streamID, increment)
}

// NewPriorityFrame is an alias for PriorityF.
func NewPriorityFrame(streamID, dependency uint32, weight uint8, exclusive bool) Frame {
	return PriorityF(streamID, dependency, weight, exclusive)
}
