package h2state

import (
	"encoding/binary"
	"io"
)

const (
	FrameData           uint8 = 0x0
	FrameHeaders        uint8 = 0x1
	FramePriority       uint8 = 0x2
	FrameRSTStream      uint8 = 0x3
	FrameSettings       uint8 = 0x4
	FramePushPromise    uint8 = 0x5
	FramePing           uint8 = 0x6
	FrameGoAway         uint8 = 0x7
	FrameWindowUpdate   uint8 = 0x8
	FrameContinuation   uint8 = 0x9
	FramePriorityUpdate uint8 = 0x10
)

const (
	FlagEndStream  uint8 = 0x1
	FlagAck        uint8 = 0x1
	FlagEndHeaders uint8 = 0x4
	FlagPadded     uint8 = 0x8
	FlagPriority   uint8 = 0x20
)

const (
	DefaultFrameSize             = 16384
	MaxFrameSizeUpperBound       = 1<<24 - 1
	MaxWindowSize          int64 = 1<<31 - 1
	DefaultWindowSize            = 65535
	FrameHeaderSize              = 9
)

type RawFrame struct {
	Type     uint8
	Flags    uint8
	StreamID uint32
	Payload  []byte
}

func (f *RawFrame) EndStream() bool  { return f.Flags&FlagEndStream != 0 }
func (f *RawFrame) Ack() bool        { return f.Flags&FlagAck != 0 }
func (f *RawFrame) EndHeaders() bool { return f.Flags&FlagEndHeaders != 0 }
func (f *RawFrame) Padded() bool     { return f.Flags&FlagPadded != 0 }

func ReadFrame(r io.Reader, maxFrameSize uint32) (*RawFrame, error) {
	var hdr [FrameHeaderSize]byte
	if _, err := io.ReadFull(r, hdr[:]); err != nil {
		return nil, err
	}
	length := uint32(hdr[0])<<16 | uint32(hdr[1])<<8 | uint32(hdr[2])
	if length > maxFrameSize {
		return nil, &ConnectionError{
			Code:   ErrCodeFrameSize,
			Reason: "frame payload exceeds MAX_FRAME_SIZE",
		}
	}
	if hdr[5]&0x80 != 0 {
		return nil, &ConnectionError{Code: ErrCodeProtocol, Reason: "reserved bit set on frame header"}
	}
	f := &RawFrame{
		Type:     hdr[3],
		Flags:    hdr[4],
		StreamID: binary.BigEndian.Uint32(hdr[5:]) & 0x7fffffff,
		Payload:  make([]byte, length),
	}
	if length > 0 {
		if _, err := io.ReadFull(r, f.Payload); err != nil {
			return nil, err
		}
	}
	return f, nil
}

func (f *RawFrame) Marshal() []byte {
	n := len(f.Payload)
	buf := make([]byte, FrameHeaderSize+n)
	buf[0] = byte(n >> 16)
	buf[1] = byte(n >> 8)
	buf[2] = byte(n)
	buf[3] = f.Type
	buf[4] = f.Flags
	binary.BigEndian.PutUint32(buf[5:], f.StreamID&0x7fffffff)
	copy(buf[FrameHeaderSize:], f.Payload)
	return buf
}

func marshalFrame(typ uint8, flags uint8, streamID uint32, payload []byte) *RawFrame {
	return &RawFrame{Type: typ, Flags: flags, StreamID: streamID & 0x7fffffff, Payload: payload}
}

func DataFrame(streamID uint32, data []byte, endStream bool) *RawFrame {
	flags := uint8(0)
	if endStream {
		flags = FlagEndStream
	}
	return marshalFrame(FrameData, flags, streamID, data)
}

func HeadersFrame(streamID uint32, headerBlock []byte, endStream, endHeaders bool) *RawFrame {
	flags := uint8(0)
	if endHeaders {
		flags |= FlagEndHeaders
	}
	if endStream {
		flags |= FlagEndStream
	}
	return marshalFrame(FrameHeaders, flags, streamID, headerBlock)
}

func ContinuationFrame(streamID uint32, headerBlock []byte, endHeaders bool) *RawFrame {
	flags := uint8(0)
	if endHeaders {
		flags = FlagEndHeaders
	}
	return marshalFrame(FrameContinuation, flags, streamID, headerBlock)
}

func SettingsFrame(ack bool, settings ...Setting) *RawFrame {
	flags := uint8(0)
	if ack {
		return marshalFrame(FrameSettings, FlagAck, 0, nil)
	}
	payload := make([]byte, 6*len(settings))
	for i, s := range settings {
		binary.BigEndian.PutUint16(payload[i*6:], s.ID)
		binary.BigEndian.PutUint32(payload[i*6+2:], s.Value)
	}
	return marshalFrame(FrameSettings, flags, 0, payload)
}

func WindowUpdateFrame(streamID uint32, increment uint32) *RawFrame {
	payload := make([]byte, 4)
	binary.BigEndian.PutUint32(payload, increment&0x7fffffff)
	return marshalFrame(FrameWindowUpdate, 0, streamID, payload)
}

func PingFrame(opaque [8]byte, ack bool) *RawFrame {
	flags := uint8(0)
	if ack {
		flags = FlagAck
	}
	return marshalFrame(FramePing, flags, 0, opaque[:])
}

func GoAwayFrame(lastStreamID uint32, code ErrorCode, debug []byte) *RawFrame {
	payload := make([]byte, 8+len(debug))
	binary.BigEndian.PutUint32(payload[0:], lastStreamID&0x7fffffff)
	binary.BigEndian.PutUint32(payload[4:], uint32(code))
	copy(payload[8:], debug)
	return marshalFrame(FrameGoAway, 0, 0, payload)
}

func RSTStreamFrame(streamID uint32, code ErrorCode) *RawFrame {
	payload := make([]byte, 4)
	binary.BigEndian.PutUint32(payload, uint32(code))
	return marshalFrame(FrameRSTStream, 0, streamID, payload)
}

func PriorityUpdateFrame(prioritizedStreamID uint32, fieldValue string) *RawFrame {
	payload := make([]byte, 4+len(fieldValue))
	binary.BigEndian.PutUint32(payload[0:], prioritizedStreamID&0x7fffffff)
	copy(payload[4:], fieldValue)
	return marshalFrame(FramePriorityUpdate, 0, 0, payload)
}

func (f *RawFrame) WindowUpdateIncrement() uint32 {
	if len(f.Payload) < 4 {
		return 0
	}
	return binary.BigEndian.Uint32(f.Payload[0:4]) & 0x7fffffff
}

func (f *RawFrame) RSTStreamCode() ErrorCode {
	if len(f.Payload) < 4 {
		return 0
	}
	return ErrorCode(binary.BigEndian.Uint32(f.Payload[0:4]))
}

func (f *RawFrame) GoAwayInfo() (lastStreamID uint32, code ErrorCode, debug []byte) {
	if len(f.Payload) < 8 {
		return 0, 0, nil
	}
	lastStreamID = binary.BigEndian.Uint32(f.Payload[0:4]) & 0x7fffffff
	code = ErrorCode(binary.BigEndian.Uint32(f.Payload[4:8]))
	debug = f.Payload[8:]
	return
}

func (f *RawFrame) SettingsPayload() []Setting {
	if len(f.Payload)%6 != 0 {
		return nil
	}
	out := make([]Setting, 0, len(f.Payload)/6)
	for i := 0; i+6 <= len(f.Payload); i += 6 {
		out = append(out, Setting{
			ID:    binary.BigEndian.Uint16(f.Payload[i:]),
			Value: binary.BigEndian.Uint32(f.Payload[i+2:]),
		})
	}
	return out
}

func (f *RawFrame) PriorityUpdateInfo() (streamID uint32, fieldValue string) {
	if len(f.Payload) < 4 {
		return 0, ""
	}
	streamID = binary.BigEndian.Uint32(f.Payload[0:4]) & 0x7fffffff
	fieldValue = string(f.Payload[4:])
	return
}

func (f *RawFrame) DataContent() ([]byte, error) {
	payload := f.Payload
	if f.Padded() {
		if len(payload) < 1 {
			return nil, &ConnectionError{Code: ErrCodeProtocol, Reason: "malformed padded DATA frame"}
		}
		padLen := int(payload[0])
		if padLen >= len(payload) {
			return nil, &StreamError{StreamID: f.StreamID, Code: ErrCodeProtocol, Reason: "PADLENGTH exceeds DATA payload"}
		}
		payload = payload[1 : len(payload)-padLen]
	}
	return payload, nil
}
