package amqpsec

import (
	"bytes"
	"encoding/binary"
	"fmt"
)

// Parser incrementally decodes a raw AMQP 0-9-1 byte stream into frames.
// It first requires the exact protocol header "AMQP\x00\x00\x09\x01",
// then decodes 7-octet frame headers, payloads and frame-end octets.
//
// A Parser is not safe for concurrent use; serialize Feed calls, e.g. via
// Connection which provides its own synchronization.
type Parser struct {
	frameMax uint32
	buf      []byte
	greeted  bool
	failed   error
}

// NewParser returns a Parser enforcing cfg.FrameMax (0 means unlimited).
func NewParser(cfg Config) *Parser {
	return &Parser{frameMax: cfg.FrameMax}
}

// Feed appends data to the stream and returns every frame completed by
// it. The first violation is returned as a *ViolationError and latched:
// all subsequent Feed calls return the same error, so the caller must
// treat the connection as blocked.
func (p *Parser) Feed(data []byte) ([]Frame, error) {
	if p.failed != nil {
		return nil, p.failed
	}
	p.buf = append(p.buf, data...)
	var frames []Frame
	for {
		if !p.greeted {
			if len(p.buf) < len(ProtocolHeader) {
				if !bytes.HasPrefix(ProtocolHeader, p.buf) {
					return nil, p.fail(&ViolationError{Kind: KindProtocol, Msg: "invalid protocol header"})
				}
				break
			}
			if !bytes.Equal(p.buf[:len(ProtocolHeader)], ProtocolHeader) {
				return nil, p.fail(&ViolationError{Kind: KindProtocol, Msg: "invalid protocol header"})
			}
			p.buf = p.buf[len(ProtocolHeader):]
			p.greeted = true
			continue
		}
		if len(p.buf) < frameHeaderSize {
			break
		}
		frameType := p.buf[0]
		channel := binary.BigEndian.Uint16(p.buf[1:3])
		size := binary.BigEndian.Uint32(p.buf[3:7])
		if err := p.validateHeader(frameType, channel, size); err != nil {
			return nil, p.fail(err)
		}
		total := frameHeaderSize + int(size) + 1
		if len(p.buf) < total {
			break
		}
		if p.buf[total-1] != FrameEnd {
			return nil, p.fail(&ViolationError{
				Kind:    KindProtocol,
				Channel: channel,
				Msg:     fmt.Sprintf("invalid frame-end octet 0x%02X, want 0x%02X", p.buf[total-1], FrameEnd),
			})
		}
		payload := make([]byte, size)
		copy(payload, p.buf[frameHeaderSize:frameHeaderSize+int(size)])
		frames = append(frames, Frame{Type: frameType, Channel: channel, Payload: payload})
		p.buf = p.buf[total:]
	}
	return frames, nil
}

func (p *Parser) validateHeader(frameType byte, channel uint16, size uint32) error {
	switch frameType {
	case FrameMethod, FrameHeader, FrameBody, FrameHeartbeat:
	default:
		return &ViolationError{
			Kind:    KindProtocol,
			Channel: channel,
			Msg:     fmt.Sprintf("unknown frame type %d", frameType),
		}
	}
	if frameType == FrameHeartbeat && size != 0 {
		return &ViolationError{
			Kind:    KindProtocol,
			Channel: channel,
			Msg:     "heartbeat frame with non-empty payload",
		}
	}
	if p.frameMax != 0 && uint64(size)+frameOverhead > uint64(p.frameMax) {
		return &ViolationError{
			Kind:    KindFrameMax,
			Channel: channel,
			Msg:     fmt.Sprintf("frame size %d exceeds negotiated frame-max %d", uint64(size)+frameOverhead, p.frameMax),
		}
	}
	return nil
}

func (p *Parser) fail(err error) error {
	p.failed = err
	return err
}
