package usm

import (
	"encoding/binary"
	"fmt"
	"strconv"
	"strings"
)

type berTLV struct {
	tag          int
	rawStart     int
	headerLength int
	contentStart int
	length       int
}

func (t berTLV) end() int {
	return t.contentStart + t.length
}

func readBERTLV(message []byte, offset int) (berTLV, error) {
	if offset < 0 || offset >= len(message) {
		return berTLV{}, fmt.Errorf("%w: TLV offset %d is outside message", ErrInvalidBER, offset)
	}

	tag := message[offset]
	headerLength := 1
	if tag&0x1f == 0x1f {
		return berTLV{}, fmt.Errorf("%w: high-tag-number form is not supported", ErrInvalidBER)
	}
	if offset+1 >= len(message) {
		return berTLV{}, fmt.Errorf("%w: truncated length", ErrInvalidBER)
	}

	firstLengthByte := message[offset+1]
	var length int
	if firstLengthByte < 0x80 {
		length = int(firstLengthByte)
		headerLength = 2
	} else {
		lengthOctets := int(firstLengthByte & 0x7f)
		if lengthOctets == 0 || lengthOctets > 8 || offset+2+lengthOctets > len(message) {
			return berTLV{}, fmt.Errorf("%w: invalid long-form length", ErrInvalidBER)
		}
		for i := 0; i < lengthOctets; i++ {
			length = (length << 8) | int(message[offset+2+i])
		}
		headerLength = 2 + lengthOctets
	}

	contentStart := offset + headerLength
	if length < 0 || contentStart+length > len(message) {
		return berTLV{}, fmt.Errorf("%w: TLV length exceeds message", ErrInvalidBER)
	}

	return berTLV{
		tag:          int(tag),
		rawStart:     offset,
		headerLength: headerLength,
		contentStart: contentStart,
		length:       length,
	}, nil
}

func berChildren(message []byte, parent berTLV) ([]berTLV, error) {
	children := make([]berTLV, 0, 4)
	offset := parent.contentStart
	end := parent.end()
	for offset < end {
		child, err := readBERTLV(message, offset)
		if err != nil {
			return nil, err
		}
		if child.end() > end {
			return nil, fmt.Errorf("%w: child TLV exceeds parent", ErrInvalidBER)
		}
		children = append(children, child)
		offset = child.end()
	}
	if offset != end {
		return nil, fmt.Errorf("%w: trailing bytes in TLV content", ErrInvalidBER)
	}
	return children, nil
}

func encodeBERLength(length int) []byte {
	if length < 0 {
		panic("usm: negative BER length")
	}
	if length < 0x80 {
		return []byte{byte(length)}
	}

	var buffer [8]byte
	binary.BigEndian.PutUint64(buffer[:], uint64(length))
	first := 0
	for first < 7 && buffer[first] == 0 {
		first++
	}
	lengthOctets := 8 - first
	encoded := make([]byte, 0, lengthOctets+1)
	encoded = append(encoded, byte(0x80|lengthOctets))
	encoded = append(encoded, buffer[first:]...)
	return encoded
}

func appendTLV(dst []byte, tag byte, content []byte) []byte {
	dst = append(dst, tag)
	dst = append(dst, encodeBERLength(len(content))...)
	dst = append(dst, content...)
	return dst
}

func encodeInteger(value int64) []byte {
	if value >= 0 {
		var buffer [8]byte
		binary.BigEndian.PutUint64(buffer[:], uint64(value))
		first := 0
		for first < 7 && buffer[first] == 0 {
			first++
		}
		raw := append([]byte(nil), buffer[first:]...)
		if raw[0]&0x80 != 0 {
			raw = append([]byte{0x00}, raw...)
		}
		return appendTLV(nil, 0x02, raw)
	}

	value = -value
	var buffer [8]byte
	binary.BigEndian.PutUint64(buffer[:], uint64(value))
	first := 0
	for first < 7 && buffer[first] == 0 {
		first++
	}
	raw := append([]byte(nil), buffer[first:]...)
	if raw[0]&0x80 == 0 {
		raw = append([]byte{0xff}, raw...)
	} else {
		for i := range raw {
			raw[i] = ^raw[i]
		}
		raw[len(raw)-1]++
	}
	return appendTLV(nil, 0x02, raw)
}

func decodeInteger(content []byte) (int64, error) {
	if len(content) == 0 || len(content) > 8 {
		return 0, fmt.Errorf("%w: invalid INTEGER content", ErrInvalidBER)
	}
	var value int64
	for _, octet := range content {
		value = (value << 8) | int64(octet)
	}
	if content[0]&0x80 != 0 {
		value -= int64(1) << (8 * len(content))
	}
	return value, nil
}

func encodeOctetString(value []byte) []byte {
	return appendTLV(nil, 0x04, value)
}

func concatBytes(parts ...[]byte) []byte {
	length := 0
	for _, part := range parts {
		length += len(part)
	}
	combined := make([]byte, 0, length)
	for _, part := range parts {
		combined = append(combined, part...)
	}
	return combined
}

func encodeBase128(value uint64) []byte {
	var reversed [10]byte
	length := 0
	for {
		reversed[length] = byte(value&0x7f) | 0x80
		length++
		value >>= 7
		if value == 0 {
			break
		}
	}
	out := make([]byte, length)
	for i := 0; i < length; i++ {
		out[i] = reversed[length-1-i]
	}
	out[length-1] &= 0x7f
	return out
}

func decodeBase128(content []byte, offset int) (uint64, int, error) {
	var value uint64
	start := offset
	for offset < len(content) {
		octet := content[offset]
		value = (value << 7) | uint64(octet&0x7f)
		offset++
		if octet&0x80 == 0 {
			return value, offset, nil
		}
	}
	return 0, start, fmt.Errorf("%w: truncated OID subidentifier", ErrInvalidBER)
}

func EncodeOID(oid string) ([]byte, error) {
	parts := strings.Split(oid, ".")
	if len(parts) < 2 {
		return nil, fmt.Errorf("%w: OID %q", ErrInvalidBER, oid)
	}
	values := make([]uint64, len(parts))
	for i, part := range parts {
		value, err := strconv.ParseUint(part, 10, 64)
		if err != nil {
			return nil, fmt.Errorf("%w: OID component %q", ErrInvalidBER, part)
		}
		values[i] = value
	}
	if values[0] > 2 || values[1] > 39 {
		return nil, fmt.Errorf("%w: invalid first OID components", ErrInvalidBER)
	}
	content := encodeBase128(values[0]*40 + values[1])
	for _, value := range values[2:] {
		content = append(content, encodeBase128(value)...)
	}
	return appendTLV(nil, 0x06, content), nil
}

func DecodeOID(content []byte) (string, error) {
	if len(content) == 0 {
		return "", fmt.Errorf("%w: empty OID", ErrInvalidBER)
	}
	first, offset, err := decodeBase128(content, 0)
	if err != nil {
		return "", err
	}
	parts := []string{
		strconv.FormatUint(first/40, 10),
		strconv.FormatUint(first%40, 10),
	}
	for offset < len(content) {
		value, next, err := decodeBase128(content, offset)
		if err != nil {
			return "", err
		}
		parts = append(parts, strconv.FormatUint(value, 10))
		offset = next
	}
	return strings.Join(parts, "."), nil
}
