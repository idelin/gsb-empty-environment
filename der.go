package kerberos

import (
	"errors"
	"fmt"
)

// DER tag bytes used by Kerberos v5 structures.  Kerberos uses the
// ASN.1 DER subset of BER; indefinite lengths and non-minimal lengths are
// intentionally rejected by this package.
const (
	tagInteger            byte = 0x02
	tagOctetString        byte = 0x04
	tagGeneralString      byte = 0x1b
	tagSequence           byte = 0x30
	tagBitString          byte = 0x03
	tagContextConstructed byte = 0xa0
)

var (
	// ErrDER is returned when a structure is not canonical DER.
	ErrDER = errors.New("kerberos: invalid DER")
	// ErrTrailingData is returned when bytes remain after a complete value.
	ErrTrailingData = errors.New("kerberos: trailing data")
)

type derValue struct {
	tag     byte
	content []byte
	raw     []byte
}

func derError(format string, args ...any) error {
	return fmt.Errorf("%w: %s", ErrDER, fmt.Sprintf(format, args...))
}

// readDERValue reads exactly one canonical DER value from the beginning of b.
// It returns the value and the number of bytes consumed.
func readDERValue(b []byte) (derValue, int, error) {
	if len(b) < 2 {
		return derValue{}, 0, derError("truncated header")
	}
	if b[0]&0x1f == 0x1f {
		return derValue{}, 0, derError("high-tag-number form is not supported")
	}

	tag := b[0]
	offset := 1
	first := b[offset]
	offset++

	var length int
	switch {
	case first < 0x80:
		length = int(first)
	case first == 0x80:
		return derValue{}, 0, derError("indefinite length is forbidden")
	default:
		n := int(first & 0x7f)
		if n == 0 || n > 8 {
			return derValue{}, 0, derError("invalid length-of-length")
		}
		if len(b)-offset < n {
			return derValue{}, 0, derError("truncated long-form length")
		}
		if b[offset] == 0 {
			return derValue{}, 0, derError("non-minimal long-form length")
		}
		var l uint64
		for i := 0; i < n; i++ {
			l = (l << 8) | uint64(b[offset+i])
		}
		offset += n
		if l < 128 {
			return derValue{}, 0, derError("long-form length used for a short value")
		}
		if l > uint64(len(b)-offset) {
			return derValue{}, 0, derError("length exceeds input")
		}
		length = int(l)
	}

	if length < 0 || length > len(b)-offset {
		return derValue{}, 0, derError("truncated content")
	}
	end := offset + length
	return derValue{
		tag:     tag,
		content: b[offset:end],
		raw:     b[:end],
	}, end, nil
}

func readOneDER(b []byte, want byte) (derValue, error) {
	v, n, err := readDERValue(b)
	if err != nil {
		return derValue{}, err
	}
	if want != 0 && v.tag != want {
		return derValue{}, derError("unexpected tag 0x%02x, want 0x%02x", v.tag, want)
	}
	if n != len(b) {
		return derValue{}, fmt.Errorf("%w: %d byte(s) after value", ErrTrailingData, len(b)-n)
	}
	return v, nil
}

type contextField struct {
	tag     int
	content []byte
}

// readContextFields parses the body of a SEQUENCE containing only explicit
// context-specific constructed fields.  Tag numbers must be strictly
// increasing, which rejects duplicate, reordered, and unknown fields.
func readContextFields(body []byte, maxTag int) ([]contextField, error) {
	var fields []contextField
	last := -1
	for len(body) > 0 {
		v, n, err := readDERValue(body)
		if err != nil {
			return nil, err
		}
		if v.tag&0xc0 != 0x80 || v.tag&0x20 == 0 {
			return nil, derError("expected constructed context-specific tag, got 0x%02x", v.tag)
		}
		number := int(v.tag & 0x1f)
		if number > maxTag {
			return nil, derError("unknown context tag [%d]", number)
		}
		if number <= last {
			return nil, derError("context tags are not strictly increasing")
		}
		// Every field is explicit in RFC 4120 and therefore must contain
		// exactly one complete DER value.
		if _, err := readOneDER(v.content, 0); err != nil {
			return nil, derError("context tag [%d] is not a single explicit value: %v", number, err)
		}
		fields = append(fields, contextField{tag: number, content: v.content})
		last = number
		body = body[n:]
	}
	return fields, nil
}

func fieldMap(fields []contextField) map[int]contextField {
	m := make(map[int]contextField, len(fields))
	for _, f := range fields {
		m[f.tag] = f
	}
	return m
}

func requireFields(m map[int]contextField, required ...int) error {
	for _, tag := range required {
		if _, ok := m[tag]; !ok {
			return derError("missing required context tag [%d]", tag)
		}
	}
	return nil
}

func innerValue(m map[int]contextField, tag int) derValue {
	v, _ := readOneDER(m[tag].content, 0)
	return v
}

func parseInteger(v derValue, bits int) (uint64, error) {
	if v.tag != tagInteger {
		return 0, derError("expected INTEGER, got tag 0x%02x", v.tag)
	}
	b := v.content
	if len(b) == 0 {
		return 0, derError("empty INTEGER")
	}
	if b[0]&0x80 != 0 {
		return 0, derError("negative INTEGER is not allowed")
	}
	if len(b) > 1 && b[0] == 0 {
		if b[1]&0x80 != 0 {
			// A single leading zero is required to keep a positive value
			// positive when its high bit is set.
			b = b[1:]
		} else {
			return 0, derError("INTEGER has redundant leading zero")
		}
	}
	if len(b) > 8 {
		return 0, derError("INTEGER is too large")
	}
	var value uint64
	for _, x := range b {
		value = (value << 8) | uint64(x)
	}
	if bits < 64 && value >= uint64(1)<<bits {
		return 0, derError("INTEGER does not fit in %d bits", bits)
	}
	return value, nil
}

func parseInt32(v derValue) (int32, error) {
	value, err := parseInteger(v, 31)
	if err != nil {
		return 0, err
	}
	return int32(value), nil
}

func parseUInt32(v derValue) (uint32, error) {
	value, err := parseInteger(v, 32)
	if err != nil {
		return 0, err
	}
	return uint32(value), nil
}

func parseOctetString(v derValue) ([]byte, error) {
	if v.tag != tagOctetString {
		return nil, derError("expected OCTET STRING, got tag 0x%02x", v.tag)
	}
	return v.content, nil
}

func parseGeneralString(v derValue) (string, error) {
	if v.tag != tagGeneralString {
		return "", derError("expected GeneralString, got tag 0x%02x", v.tag)
	}
	return string(v.content), nil
}

func parseBitString32(v derValue) (uint32, error) {
	if v.tag != tagBitString {
		return 0, derError("expected BIT STRING, got tag 0x%02x", v.tag)
	}
	b := v.content
	if len(b) != 5 {
		return 0, derError("TicketFlags/APOptions must be a 32-bit BIT STRING")
	}
	if b[0] != 0 {
		return 0, derError("BIT STRING has unused bits")
	}
	return uint32(b[1])<<24 | uint32(b[2])<<16 | uint32(b[3])<<8 | uint32(b[4]), nil
}
