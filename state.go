package syslog

import (
	"errors"
	"fmt"
	"math"
)

type framePhase uint8

const (
	phaseBoundary framePhase = iota
	phaseBOM1
	phaseBOM2
	phaseLength
	phaseOctetBody
	phaseLineBody
)

type frameParser struct {
	options      Options
	feedBase     int64
	pos          int64
	phase        framePhase
	frameStart   int64
	payloadStart int64
	bomStart     int64
	length       uint64
	lengthDigits int
	expected     int
	received     int
	crPending    bool
	crOffset     int64
	message      messageParser
	terminalErr  error
}

func newFrameParser(options ...Option) *frameParser {
	parser := &frameParser{options: normalizeOptions(options)}
	parser.message.reset()
	return parser
}

func (p *frameParser) feed(data []byte, emit func(*Message)) (int, error) {
	if p.terminalErr != nil {
		return 0, p.terminalErr
	}

	p.feedBase = p.pos
	for index, b := range data {
		offset := p.feedBase + int64(index)
		if err := p.feedByte(b, offset, emit); err != nil {
			p.annotateParseError(err)
			p.terminalErr = err
			return index + 1, err
		}
	}
	p.pos = p.feedBase + int64(len(data))
	return len(data), nil
}

func (p *frameParser) close() error {
	if p.terminalErr != nil {
		return p.terminalErr
	}

	var err error
	switch p.phase {
	case phaseBoundary:
		return nil
	case phaseBOM1, phaseBOM2:
		err = p.parseError(p.bomStart, CodeTruncatedStream, ErrTruncatedStream, 0,
			"truncated UTF-8 BOM prefix")
	case phaseLength:
		err = p.parseError(p.frameStart, CodeInvalidFrameLength, ErrInvalidFrameLength, 0,
			"octet-count length is incomplete before SP")
	case phaseOctetBody:
		err = p.parseError(p.pos, CodeTruncatedStream, ErrTruncatedStream, 0,
			"truncated octet-counted message: received %d of %d bytes", p.received, p.expected)
	case phaseLineBody:
		if p.crPending {
			if feedErr := p.message.feed('\r', p.crOffset); feedErr != nil {
				err = feedErr
				break
			}
			p.crPending = false
		}
		if _, finishErr := p.message.finish(p.pos); finishErr != nil {
			err = finishErr
			break
		}
		err = p.parseError(p.pos, CodeTruncatedStream, ErrTruncatedStream, '\n',
			"non-transparent frame is missing LF delimiter")
	}

	if err != nil {
		p.annotateParseError(err)
		p.terminalErr = err
		return err
	}
	return nil
}

func (p *frameParser) annotateParseError(err error) {
	var parseErr *ParseError
	if errors.As(err, &parseErr) && parseErr.FrameOffset == 0 {
		parseErr.FrameOffset = p.frameStart
	}
}

func (p *frameParser) feedByte(b byte, offset int64, emit func(*Message)) error {
	switch p.phase {
	case phaseBOM1:
		if b == 0xBB {
			p.phase = phaseBOM2
			return nil
		}
		return p.parseError(offset, CodeInvalidFraming, ErrInvalidFraming, b,
			"expected UTF-8 BOM second byte 0xBB after 0xEF")

	case phaseBOM2:
		if b == 0xBF {
			p.phase = phaseBoundary
			return nil
		}
		return p.parseError(offset, CodeInvalidFraming, ErrInvalidFraming, b,
			"expected UTF-8 BOM third byte 0xBF after 0xEF 0xBB")

	case phaseLength:
		return p.feedLength(b, offset)

	case phaseOctetBody:
		return p.feedOctetByte(b, offset, emit)

	case phaseLineBody:
		return p.feedLineByte(b, offset, emit)

	default:
		switch {
		case b == 0xEF:
			p.bomStart = offset
			p.phase = phaseBOM1
			return nil
		case b == '<':
			p.frameStart = offset
			p.payloadStart = offset
			p.phase = phaseLineBody
			p.message.reset()
			p.message.frameOffset = offset
			return p.message.feed(b, offset)
		case isDigit(b):
			p.frameStart = offset
			p.payloadStart = 0
			p.length = 0
			p.lengthDigits = 0
			p.expected = 0
			p.received = 0
			p.phase = phaseLength
			return p.feedLength(b, offset)
		default:
			return p.parseError(offset, CodeInvalidFraming, ErrInvalidFraming, b,
				"expected '<', decimal octet count, or UTF-8 BOM at frame boundary")
		}
	}
}

func (p *frameParser) feedLength(b byte, offset int64) error {
	if isDigit(b) {
		digit := uint64(b - '0')
		if p.length > (math.MaxUint64-digit)/10 {
			return p.parseError(offset, CodeInvalidFrameLength, ErrInvalidFrameLength, b,
				"octet count overflows uint64")
		}
		p.length = p.length*10 + digit
		p.lengthDigits++

		if p.length > uint64(maxInt) {
			return p.parseError(offset, CodeInvalidFrameLength, ErrInvalidFrameLength, b,
				"octet count exceeds platform integer range")
		}
		if p.length > uint64(p.options.MaxMessageSize) {
			return p.parseError(offset, CodeFrameTooLarge, ErrFrameTooLarge, b,
				"octet count %d exceeds maximum message size %d", p.length, p.options.MaxMessageSize)
		}
		return nil
	}

	if b == ' ' {
		if p.lengthDigits == 0 || p.length == 0 {
			return p.parseError(offset, CodeInvalidFrameLength, ErrInvalidFrameLength, b,
				"octet-count length must be a positive decimal integer")
		}
		p.expected = int(p.length)
		p.received = 0
		p.payloadStart = offset + 1
		p.message.reset()
		p.message.frameOffset = p.frameStart
		p.phase = phaseOctetBody
		return nil
	}

	return p.parseError(offset, CodeInvalidFrameLength, ErrInvalidFrameLength, b,
		"octet count must be terminated by a single SP byte")
}

func (p *frameParser) feedOctetByte(b byte, offset int64, emit func(*Message)) error {
	if p.received >= p.expected {
		return p.parseError(offset, CodeInvalidFraming, ErrInvalidFraming, b,
			"byte outside declared octet-counted frame")
	}
	if p.received >= p.options.MaxMessageSize {
		return p.parseError(offset, CodeFrameTooLarge, ErrFrameTooLarge, b,
			"message exceeds maximum message size %d", p.options.MaxMessageSize)
	}

	if err := p.message.feed(b, offset); err != nil {
		return err
	}
	p.received++

	if p.received == p.expected {
		message, err := p.message.finish(offset + 1)
		if err != nil {
			return err
		}
		p.emitMessage(message, offset+1, emit)
		p.resetFrame()
	}
	return nil
}

func (p *frameParser) feedLineByte(b byte, offset int64, emit func(*Message)) error {
	if b == '\n' {
		message, err := p.message.finish(offset)
		if err != nil {
			return err
		}
		p.emitMessage(message, offset+1, emit)
		p.resetFrame()
		return nil
	}

	if b == '\r' {
		if p.crPending {
			if err := p.message.feed('\r', p.crOffset); err != nil {
				return err
			}
		}
		p.crPending = true
		p.crOffset = offset
		return nil
	}

	if p.crPending {
		p.crPending = false
		if err := p.message.feed('\r', p.crOffset); err != nil {
			return err
		}
	}
	return p.message.feed(b, offset)
}

func (p *frameParser) emitMessage(message *Message, endOffset int64, emit func(*Message)) {
	message.FrameOffset = p.frameStart
	message.MessageOffset = p.payloadStart
	message.EndOffset = endOffset
	if emit != nil {
		emit(message)
	}
}

func (p *frameParser) resetFrame() {
	p.phase = phaseBoundary
	p.frameStart = 0
	p.payloadStart = 0
	p.bomStart = 0
	p.length = 0
	p.lengthDigits = 0
	p.expected = 0
	p.received = 0
	p.crPending = false
	p.crOffset = 0
	p.message.reset()
}

func (p *frameParser) parseError(offset int64, code ErrorCode, cause error, b byte, format string, args ...any) *ParseError {
	return &ParseError{
		Offset:      offset,
		FrameOffset: p.frameStart,
		Code:        code,
		Byte:        b,
		Reason:      fmt.Sprintf(format, args...),
		Err:         cause,
	}
}
