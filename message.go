package syslog

import (
	"fmt"
	"math"
)

type messageState uint8

const (
	messagePriOpen messageState = iota
	messagePriDigits
	messageVersion
	messageTimestamp
	messageHostname
	messageAppName
	messageProcID
	messageMsgID
	messageSD
	messageBody
)

type messageParser struct {
	frameOffset    int64
	event          Message
	state          messageState
	field          []byte
	fieldStart     int64
	priority       int
	priorityDigits int
	version        uint64
	versionDigits  int
	sd             sdParser
	body           []byte
}

func (m *messageParser) reset() {
	*m = messageParser{}
}

func (m *messageParser) feed(b byte, offset int64) error {
	switch m.state {
	case messagePriOpen:
		if b != '<' {
			return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "RFC 5424 message must begin with '<'")
		}
		m.state = messagePriDigits
		return nil

	case messagePriDigits:
		if isDigit(b) {
			m.priority = m.priority*10 + int(b-'0')
			m.priorityDigits++
			if m.priorityDigits > 3 || m.priority > 191 {
				return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b,
					"PRIVAL must be 1-3 digits and in range 0-191")
			}
			return nil
		}
		if b == '>' && m.priorityDigits > 0 {
			m.event.Priority = m.priority
			m.event.Facility = m.priority >> 3
			m.event.Severity = m.priority & 0x07
			m.state = messageVersion
			return nil
		}
		return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "expected PRIVAL digits followed by '>'")

	case messageVersion:
		if isDigit(b) {
			digit := uint64(b - '0')
			if m.version > (math.MaxUint64-digit)/10 {
				return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "syslog version overflows uint64")
			}
			m.version = m.version*10 + digit
			m.versionDigits++
			if m.version > uint64(maxInt) {
				return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "syslog version exceeds platform integer range")
			}
			return nil
		}
		if b == ' ' && m.versionDigits > 0 {
			m.event.Version = int(m.version)
			m.field = m.field[:0]
			m.state = messageTimestamp
			return nil
		}
		return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "expected version digits followed by SP")

	case messageTimestamp, messageHostname, messageAppName, messageProcID, messageMsgID:
		if b == ' ' {
			return m.endHeaderField(offset)
		}
		if len(m.field) == 0 {
			m.fieldStart = offset
		}
		m.field = append(m.field, b)
		return nil

	case messageSD:
		completed, err := m.sd.feed(b, offset)
		if err != nil {
			return err
		}
		if completed {
			m.event.StructuredData = m.sd.data
			m.state = messageBody
		}
		return nil

	case messageBody:
		m.body = append(m.body, b)
		return nil

	default:
		return m.errorf(offset, CodeInvalidMessage, ErrInvalidMessage, b, "message parser in unexpected state %d", m.state)
	}
}

func (m *messageParser) endHeaderField(spaceOffset int64) error {
	if len(m.field) == 0 {
		return m.errorf(spaceOffset, CodeInvalidMessage, ErrInvalidMessage, ' ', "empty RFC 5424 header field")
	}
	value := string(m.field)

	switch m.state {
	case messageTimestamp:
		m.event.Timestamp = value
		if value != "-" {
			parsed, err := parseTimestamp(value)
			if err != nil {
				return m.errorf(m.fieldStart, CodeInvalidMessage, ErrInvalidMessage, 0,
					"invalid RFC 5424 timestamp %q: %v", value, err)
			}
			m.event.Time = parsed
			m.event.HasTimestamp = true
		}
		m.state = messageHostname

	case messageHostname:
		m.event.Hostname = value
		m.state = messageAppName

	case messageAppName:
		m.event.AppName = value
		m.state = messageProcID

	case messageProcID:
		m.event.ProcID = value
		m.state = messageMsgID

	case messageMsgID:
		m.event.MsgID = value
		m.state = messageSD
	}

	m.field = m.field[:0]
	return nil
}

func (m *messageParser) finish(endOffset int64) (*Message, error) {
	switch m.state {
	case messageBody:
		m.event.StructuredData = m.sd.data
	case messageSD:
		if err := m.sd.finish(endOffset); err != nil {
			return nil, err
		}
		m.event.StructuredData = m.sd.data
	default:
		return nil, m.errorf(endOffset, CodeTruncatedStream, ErrTruncatedStream, 0,
			"RFC 5424 header is incomplete")
	}

	m.event.Message = string(m.body)
	if m.event.StructuredData == nil {
		m.event.StructuredData = make(map[string]map[string]string)
	}

	message := m.event
	return &message, nil
}

func (m *messageParser) errorf(offset int64, code ErrorCode, cause error, b byte, format string, args ...any) *ParseError {
	return &ParseError{
		Offset:      offset,
		FrameOffset: m.frameOffset,
		Code:        code,
		Byte:        b,
		Reason:      fmt.Sprintf(format, args...),
		Err:         cause,
	}
}

func isDigit(b byte) bool {
	return b >= '0' && b <= '9'
}

const maxInt = int(^uint(0) >> 1)
