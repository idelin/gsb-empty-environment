package syslog

import "fmt"

type sdState uint8

const (
	sdStart sdState = iota
	sdID
	sdParamName
	sdOpenQuote
	sdValue
	sdEscape
	sdAfterQuote
	sdAfterElement
	sdNil
)

type sdParser struct {
	state        sdState
	openOffset   int64
	escapeOffset int64
	id           []byte
	name         []byte
	value        []byte
	currentID    string
	currentName  string
	data         map[string]map[string]string
}

func (s *sdParser) feed(b byte, offset int64) (bool, error) {
	switch s.state {
	case sdStart:
		switch b {
		case '[':
			s.beginElement(offset)
			s.state = sdID
			return false, nil
		case '-':
			s.state = sdNil
			return false, nil
		default:
			return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
				"structured data must start with '[' or '-'")
		}

	case sdNil:
		if b == ' ' {
			return true, nil
		}
		return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
			"NIL structured data must be followed by SP or end of message")

	case sdID:
		switch b {
		case ' ':
			if len(s.id) == 0 {
				return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b, "empty SD-ID")
			}
			s.currentID = string(s.id)
			s.ensureID()
			s.name = s.name[:0]
			s.state = sdParamName
			return false, nil
		case ']':
			if len(s.id) == 0 {
				return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b, "empty SD-ID")
			}
			s.currentID = string(s.id)
			s.ensureID()
			s.state = sdAfterElement
			return false, nil
		default:
			if !isSDNameByte(b) {
				return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
					"invalid SD-ID character 0x%02x", b)
			}
			s.id = append(s.id, b)
			return false, nil
		}

	case sdParamName:
		switch b {
		case '=':
			if len(s.name) == 0 {
				return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b, "empty parameter name")
			}
			s.currentName = string(s.name)
			s.state = sdOpenQuote
			return false, nil
		case ' ':
			return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
				"parameter name must be immediately followed by '='")
		default:
			if !isSDNameByte(b) {
				return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
					"invalid parameter-name character 0x%02x", b)
			}
			s.name = append(s.name, b)
			return false, nil
		}

	case sdOpenQuote:
		if b != '"' {
			return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
				"parameter value must begin with '\"'")
		}
		s.value = s.value[:0]
		s.state = sdValue
		return false, nil

	case sdValue:
		switch b {
		case '\\':
			s.escapeOffset = offset
			s.state = sdEscape
			return false, nil
		case '"':
			s.storeParameter()
			s.state = sdAfterQuote
			return false, nil
		default:
			s.value = append(s.value, b)
			return false, nil
		}

	case sdEscape:
		switch b {
		case '"':
			s.value = append(s.value, '"')
		case '\\':
			s.value = append(s.value, '\\')
		case ']':
			s.value = append(s.value, ']')
		default:
			return false, s.errorf(offset, CodeInvalidEscape, ErrInvalidEscape, b,
				"invalid escape sequence \\%c: only \\\" , \\\\, and \\] are permitted", b)
		}
		s.state = sdValue
		return false, nil

	case sdAfterQuote:
		switch b {
		case ' ':
			s.name = s.name[:0]
			s.state = sdParamName
			return false, nil
		case ']':
			s.state = sdAfterElement
			return false, nil
		default:
			return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
				"expected SP or ']' after closing parameter quote")
		}

	case sdAfterElement:
		switch b {
		case '[':
			s.beginElement(offset)
			s.state = sdID
			return false, nil
		case ' ':
			return true, nil
		default:
			return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b,
				"expected '[' for another SD element, SP before MSG, or end of message")
		}
	}

	return false, s.errorf(offset, CodeInvalidStructuredData, ErrInvalidStructuredData, b, "unknown SD parser state")
}

func (s *sdParser) finish(endOffset int64) error {
	switch s.state {
	case sdStart:
		return s.errorf(endOffset, CodeUnclosedStructuredData, ErrUnclosedStructuredData, 0,
			"structured data is missing")
	case sdNil, sdAfterElement:
		return nil
	case sdEscape:
		return s.errorf(s.escapeOffset, CodeInvalidEscape, ErrInvalidEscape, '\\',
			"truncated structured-data escape")
	default:
		return s.errorf(s.openOffset, CodeUnclosedStructuredData, ErrUnclosedStructuredData, '[',
			"structured-data bracket opened at offset %d is not closed", s.openOffset)
	}
}

func (s *sdParser) beginElement(offset int64) {
	s.openOffset = offset
	s.id = s.id[:0]
	s.name = s.name[:0]
	s.value = s.value[:0]
}

func (s *sdParser) ensureID() {
	if s.data == nil {
		s.data = make(map[string]map[string]string)
	}
	if s.data[s.currentID] == nil {
		s.data[s.currentID] = make(map[string]string)
	}
}

func (s *sdParser) storeParameter() {
	s.ensureID()
	s.data[s.currentID][s.currentName] = string(s.value)
}

func (s *sdParser) errorf(offset int64, code ErrorCode, cause error, b byte, format string, args ...any) *ParseError {
	return &ParseError{
		Offset: offset,
		Code:   code,
		Byte:   b,
		Reason: fmt.Sprintf(format, args...),
		Err:    cause,
	}
}

func isSDNameByte(b byte) bool {
	return (b >= 'A' && b <= 'Z') ||
		(b >= 'a' && b <= 'z') ||
		(b >= '0' && b <= '9') ||
		b == '_' || b == '.' || b == '-' || b == '@'
}
