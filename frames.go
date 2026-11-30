package h2flow

// ErrorCode is an HTTP/2 error code (RFC 9113 Section 7).
type ErrorCode uint32

const (
	CodeNoError            ErrorCode = 0x0
	CodeProtocolError      ErrorCode = 0x1
	CodeInternalError      ErrorCode = 0x2
	CodeFlowControlError   ErrorCode = 0x3
	CodeSettingsTimeout    ErrorCode = 0x4
	CodeStreamClosed       ErrorCode = 0x5
	CodeFrameSizeError     ErrorCode = 0x6
	CodeRefusedStream      ErrorCode = 0x7
	CodeCancel             ErrorCode = 0x8
	CodeCompressionError   ErrorCode = 0x9
	CodeConnectError       ErrorCode = 0xa
	CodeEnhanceYourCalm    ErrorCode = 0xb
	CodeInadequateSecurity ErrorCode = 0xc
	CodeHTTP11Required     ErrorCode = 0xd
)

// SettingID identifies an HTTP/2 setting (RFC 9113 Section 6.5.2).
type SettingID uint16

const (
	SettingHeaderTableSize      SettingID = 0x1
	SettingEnablePush           SettingID = 0x2
	SettingMaxConcurrentStreams SettingID = 0x3
	SettingInitialWindowSize    SettingID = 0x4
	SettingMaxFrameSize         SettingID = 0x5
	SettingMaxHeaderListSize    SettingID = 0x6
)

// Setting is one SETTINGS payload entry.
type Setting struct {
	ID    SettingID
	Value uint32
}

// FrameType is an HTTP/2 frame type.
type FrameType uint8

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

// IsControl reports whether frames of this type should be transmitted before
// DATA. PING, SETTINGS, RST_STREAM, and WINDOW_UPDATE are the control frames
// used by the scheduler.
func (t FrameType) IsControl() bool {
	switch t {
	case FramePing, FrameSettings, FrameRSTStream, FrameWindowUpdate:
		return true
	default:
		return false
	}
}

// Frame is a transport-neutral HTTP/2 frame. Payload fields that do not apply
// to a Type are ignored.
//
// This package intentionally does not perform HPACK or HTTP semantics. The
// frame model is sufficient for a transport layer to encode on the wire or to
// hand to its existing encoder.
type Frame struct {
	Type      FrameType
	StreamID  uint32
	Data      []byte
	Increment uint32
	Settings  []Setting
	PingData  uint64
	Ack       bool
	ErrorCode ErrorCode
}

// DataFrame constructs a DATA frame.
func DataFrame(streamID uint32, data []byte) Frame {
	return Frame{Type: FrameData, StreamID: streamID, Data: data}
}

// WindowUpdateFrame constructs a WINDOW_UPDATE frame. A zero StreamID refers
// to the connection-level window.
func WindowUpdateFrame(streamID, increment uint32) Frame {
	return Frame{Type: FrameWindowUpdate, StreamID: streamID, Increment: increment}
}

// SettingsFrame constructs a SETTINGS frame.
func SettingsFrame(settings ...Setting) Frame {
	return Frame{Type: FrameSettings, Settings: append([]Setting(nil), settings...)}
}

// InitialWindowSettings constructs a SETTINGS frame containing
// SETTINGS_INITIAL_WINDOW_SIZE.
func InitialWindowSettings(window uint32) Frame {
	return SettingsFrame(Setting{ID: SettingInitialWindowSize, Value: window})
}

// MaxConcurrentStreamsSettings constructs a SETTINGS frame containing
// SETTINGS_MAX_CONCURRENT_STREAMS.
func MaxConcurrentStreamsSettings(limit uint32) Frame {
	return SettingsFrame(Setting{ID: SettingMaxConcurrentStreams, Value: limit})
}

// PingFrame constructs a PING frame. The ACK flag indicates a PING ACK.
func PingFrame(data uint64, ack bool) Frame {
	return Frame{Type: FramePing, PingData: data, Ack: ack}
}

// PingAckFrame constructs an ACK for a received PING.
func PingAckFrame(ping Frame) Frame {
	return Frame{Type: FramePing, PingData: ping.PingData, Ack: true}
}

// RSTStreamFrame constructs a RST_STREAM frame.
func RSTStreamFrame(streamID uint32, code ErrorCode) Frame {
	return Frame{Type: FrameRSTStream, StreamID: streamID, ErrorCode: code}
}

// Clone returns a frame with independent mutable payload slices.
func (f Frame) Clone() Frame {
	clone := f
	if f.Data != nil {
		clone.Data = append([]byte(nil), f.Data...)
	}
	if f.Settings != nil {
		clone.Settings = append([]Setting(nil), f.Settings...)
	}
	return clone
}
