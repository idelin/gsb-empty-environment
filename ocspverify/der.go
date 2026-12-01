package ocspverify

import (
	"errors"
	"fmt"
	"math"
	"time"
)

const (
	ClassUniversal   = 0
	ClassApplication = 1
	ClassContext     = 2
	ClassPrivate     = 3

	TagInteger         = 0x02
	TagBitString       = 0x03
	TagOctetString     = 0x04
	TagNull            = 0x05
	TagObjectID        = 0x06
	TagEnumerated      = 0x0a
	TagSequence        = 0x10
	TagSet             = 0x11
	TagGeneralizedTime = 0x18
)

var ErrMalformedDER = errors.New("ocspverify: malformed DER")

// DERTag describes the tag bytes of one DER TLV.
type DERTag struct {
	Class       int
	Number      int
	Constructed bool
}

// DERNode is one strictly parsed DER TLV. Raw includes tag and length;
// Content is the TLV value bytes.
type DERNode struct {
	Tag     DERTag
	Raw     []byte
	Content []byte
}

type derReader struct {
	b   []byte
	pos int
}

// ParseDER parses exactly one DER TLV and rejects trailing bytes.
func ParseDER(data []byte) (*DERNode, error) {
	node, end, err := parseTLV(data, 0)
	if err != nil {
		return nil, err
	}
	if end != len(data) {
		return nil, fmt.Errorf("%w: %d trailing byte(s)", ErrMalformedDER, len(data)-end)
	}
	return node, nil
}

func parseTLV(data []byte, offset int) (*DERNode, int, error) {
	start := offset
	if offset >= len(data) {
		return nil, 0, fmt.Errorf("%w: truncated tag", ErrMalformedDER)
	}

	firstTag := data[offset]
	offset++
	tag := DERTag{
		Class:       int(firstTag >> 6),
		Constructed: firstTag&0x20 != 0,
		Number:      int(firstTag & 0x1f),
	}

	if tag.Number == 0x1f {
		var number uint64
		firstSubTag := true
		for {
			if offset >= len(data) {
				return nil, 0, fmt.Errorf("%w: truncated high tag number", ErrMalformedDER)
			}
			sub := data[offset]
			offset++
			if firstSubTag && sub == 0x80 {
				return nil, 0, fmt.Errorf("%w: non-minimal high tag number", ErrMalformedDER)
			}
			firstSubTag = false
			number = (number << 7) | uint64(sub&0x7f)
			if number > uint64(math.MaxInt) {
				return nil, 0, fmt.Errorf("%w: tag number overflow", ErrMalformedDER)
			}
			if sub&0x80 == 0 {
				break
			}
		}
		tag.Number = int(number)
	}

	if offset >= len(data) {
		return nil, 0, fmt.Errorf("%w: truncated length", ErrMalformedDER)
	}
	lengthByte := data[offset]
	offset++

	var length int
	switch {
	case lengthByte < 0x80:
		length = int(lengthByte)
	case lengthByte == 0x80:
		return nil, 0, fmt.Errorf("%w: BER indefinite length is not allowed", ErrMalformedDER)
	default:
		count := int(lengthByte & 0x7f)
		if count == 0 {
			return nil, 0, fmt.Errorf("%w: invalid long length", ErrMalformedDER)
		}
		if count > 8 {
			return nil, 0, fmt.Errorf("%w: length field too large", ErrMalformedDER)
		}
		if offset+count > len(data) {
			return nil, 0, fmt.Errorf("%w: truncated long length", ErrMalformedDER)
		}
		if count > 1 && data[offset] == 0 {
			return nil, 0, fmt.Errorf("%w: non-minimal length encoding", ErrMalformedDER)
		}

		var decoded uint64
		for i := 0; i < count; i++ {
			decoded = (decoded << 8) | uint64(data[offset+i])
		}
		if decoded < 128 {
			return nil, 0, fmt.Errorf("%w: non-minimal length encoding", ErrMalformedDER)
		}
		if decoded > uint64(math.MaxInt) {
			return nil, 0, fmt.Errorf("%w: length overflow", ErrMalformedDER)
		}
		length = int(decoded)
		offset += count
	}

	contentStart := offset
	if length < 0 || length > len(data)-contentStart {
		return nil, 0, fmt.Errorf("%w: TLV content exceeds input", ErrMalformedDER)
	}
	contentEnd := contentStart + length

	return &DERNode{
		Tag:     tag,
		Raw:     data[start:contentEnd],
		Content: data[contentStart:contentEnd],
	}, contentEnd, nil
}

func newDERReader(content []byte) *derReader {
	return &derReader{b: content}
}

func (r *derReader) read() (*DERNode, error) {
	node, end, err := parseTLV(r.b, r.pos)
	if err != nil {
		return nil, err
	}
	r.pos = end
	return node, nil
}

func (r *derReader) remaining() int {
	return len(r.b) - r.pos
}

func (r *derReader) exhaust() error {
	if r.pos != len(r.b) {
		return fmt.Errorf("%w: %d unexpected byte(s) in sequence", ErrMalformedDER, len(r.b)-r.pos)
	}
	return nil
}

func (r *derReader) readUniversal(number int) (*DERNode, error) {
	node, err := r.read()
	if err != nil {
		return nil, err
	}
	if node.Tag.Class != ClassUniversal || node.Tag.Number != number {
		return nil, fmt.Errorf("%w: expected universal tag %d, got class %d tag %d", ErrMalformedDER, number, node.Tag.Class, node.Tag.Number)
	}
	if node.Tag.Constructed {
		return nil, fmt.Errorf("%w: expected primitive universal tag %d", ErrMalformedDER, number)
	}
	return node, nil
}

func (r *derReader) readConstructedUniversal(number int) (*DERNode, error) {
	node, err := r.read()
	if err != nil {
		return nil, err
	}
	if node.Tag.Class != ClassUniversal || node.Tag.Number != number {
		return nil, fmt.Errorf("%w: expected universal tag %d, got class %d tag %d", ErrMalformedDER, number, node.Tag.Class, node.Tag.Number)
	}
	if !node.Tag.Constructed {
		return nil, fmt.Errorf("%w: expected constructed universal tag %d", ErrMalformedDER, number)
	}
	return node, nil
}

func (r *derReader) readContext(number int, constructed bool) (*DERNode, error) {
	node, err := r.read()
	if err != nil {
		return nil, err
	}
	if node.Tag.Class != ClassContext || node.Tag.Number != number || node.Tag.Constructed != constructed {
		return nil, fmt.Errorf("%w: expected context tag [%d] constructed=%v, got class %d tag %d constructed=%v",
			ErrMalformedDER, number, constructed, node.Tag.Class, node.Tag.Number, node.Tag.Constructed)
	}
	return node, nil
}

func isContextTag(node *DERNode, number int, constructed bool) bool {
	return node != nil && node.Tag.Class == ClassContext && node.Tag.Number == number && node.Tag.Constructed == constructed
}

// OID is a dotted ASN.1 object identifier represented as arcs.
type OID []int

func (o OID) String() string {
	if len(o) == 0 {
		return ""
	}
	result := ""
	for i, arc := range o {
		if i > 0 {
			result += "."
		}
		result += fmt.Sprintf("%d", arc)
	}
	return result
}

func (o OID) Equal(other OID) bool {
	if len(o) != len(other) {
		return false
	}
	for i := range o {
		if o[i] != other[i] {
			return false
		}
	}
	return true
}

func parseOID(content []byte) (OID, error) {
	if len(content) == 0 {
		return nil, fmt.Errorf("%w: empty OID", ErrMalformedDER)
	}

	var subidentifiers []uint64
	for pos := 0; pos < len(content); {
		var value uint64
		groupStart := pos
		for {
			if pos >= len(content) {
				return nil, fmt.Errorf("%w: truncated OID subidentifier", ErrMalformedDER)
			}
			b := content[pos]
			pos++
			value = (value << 7) | uint64(b&0x7f)
			if b&0x80 == 0 {
				break
			}
		}
		if pos-groupStart > 1 && content[groupStart] == 0x80 {
			return nil, fmt.Errorf("%w: non-minimal OID subidentifier", ErrMalformedDER)
		}
		if value > uint64(math.MaxInt) {
			return nil, fmt.Errorf("%w: OID arc overflow", ErrMalformedDER)
		}
		subidentifiers = append(subidentifiers, value)
	}

	first := subidentifiers[0]
	var arcs OID
	switch {
	case first < 40:
		arcs = append(arcs, 0, int(first))
	case first < 80:
		arcs = append(arcs, 1, int(first-40))
	default:
		arcs = append(arcs, 2, int(first-80))
	}
	for _, arc := range subidentifiers[1:] {
		arcs = append(arcs, int(arc))
	}
	return arcs, nil
}

func parseEnumerated(content []byte) (int, error) {
	value, err := parseSignedInteger(content)
	if err != nil {
		return 0, err
	}
	if value < math.MinInt || value > math.MaxInt {
		return 0, fmt.Errorf("%w: enumerated value out of range", ErrMalformedDER)
	}
	return int(value), nil
}

func parseSignedInteger(content []byte) (int64, error) {
	if len(content) == 0 {
		return 0, fmt.Errorf("%w: empty INTEGER", ErrMalformedDER)
	}
	if len(content) > 1 {
		if content[0] == 0x00 && content[1]&0x80 == 0 {
			return 0, fmt.Errorf("%w: non-minimal positive INTEGER", ErrMalformedDER)
		}
		if content[0] == 0xff && content[1]&0x80 != 0 {
			return 0, fmt.Errorf("%w: non-minimal negative INTEGER", ErrMalformedDER)
		}
	}

	var value uint64
	for _, b := range content {
		value = (value << 8) | uint64(b)
	}
	if content[0]&0x80 == 0 {
		if value > uint64(math.MaxInt64) {
			return 0, fmt.Errorf("%w: positive INTEGER overflows int64", ErrMalformedDER)
		}
		return int64(value), nil
	}
	if len(content) >= 8 {
		if value == 0xffffffffffffffff {
			return -1, nil
		}
		return 0, fmt.Errorf("%w: negative INTEGER overflows int64", ErrMalformedDER)
	}
	return int64(^value) + 1, nil
}

type bitStringValue struct {
	UnusedBits int
	Bytes      []byte
}

func parseBitString(content []byte) (bitStringValue, error) {
	if len(content) == 0 {
		return bitStringValue{}, fmt.Errorf("%w: empty BIT STRING", ErrMalformedDER)
	}
	unused := int(content[0])
	if unused > 7 {
		return bitStringValue{}, fmt.Errorf("%w: invalid BIT STRING unused-bits count", ErrMalformedDER)
	}
	if len(content) == 1 && unused != 0 {
		return bitStringValue{}, fmt.Errorf("%w: BIT STRING has unused bits but no content", ErrMalformedDER)
	}
	if unused > 0 && content[len(content)-1]&((1<<uint(unused))-1) != 0 {
		return bitStringValue{}, fmt.Errorf("%w: non-zero padding bits in BIT STRING", ErrMalformedDER)
	}
	return bitStringValue{UnusedBits: unused, Bytes: append([]byte(nil), content[1:]...)}, nil
}

func parseBoolean(content []byte) (bool, error) {
	if len(content) != 1 {
		return false, fmt.Errorf("%w: invalid BOOLEAN length", ErrMalformedDER)
	}
	switch content[0] {
	case 0x00:
		return false, nil
	case 0xff:
		return true, nil
	default:
		return false, fmt.Errorf("%w: non-DER BOOLEAN value", ErrMalformedDER)
	}
}

func parseGeneralizedTime(content []byte) (time.Time, error) {
	text := string(content)
	if len(text) < 15 || text[len(text)-1] != 'Z' {
		return time.Time{}, fmt.Errorf("%w: GeneralizedTime must use UTC Z and seconds", ErrMalformedDER)
	}
	digits := text[:14]
	for i := 0; i < len(digits); i++ {
		if digits[i] < '0' || digits[i] > '9' {
			return time.Time{}, fmt.Errorf("%w: invalid GeneralizedTime digits", ErrMalformedDER)
		}
	}

	year := atoiDigits(digits[0:4])
	month := time.Month(atoiDigits(digits[4:6]))
	day := atoiDigits(digits[6:8])
	hour := atoiDigits(digits[8:10])
	minute := atoiDigits(digits[10:12])
	second := atoiDigits(digits[12:14])

	nanos := 0
	rest := text[14 : len(text)-1]
	if len(rest) > 0 {
		if rest[0] != '.' && rest[0] != ',' {
			return time.Time{}, fmt.Errorf("%w: invalid GeneralizedTime fractional separator", ErrMalformedDER)
		}
		fraction := rest[1:]
		if len(fraction) == 0 {
			return time.Time{}, fmt.Errorf("%w: empty GeneralizedTime fraction", ErrMalformedDER)
		}
		for _, ch := range fraction {
			if ch < '0' || ch > '9' {
				return time.Time{}, fmt.Errorf("%w: invalid GeneralizedTime fraction", ErrMalformedDER)
			}
		}
		padded := fraction
		if len(padded) > 9 {
			padded = padded[:9]
		}
		for len(padded) < 9 {
			padded += "0"
		}
		nanos = atoiDigits(padded)
	}

	if month < 1 || month > 12 || day < 1 || day > 31 || hour > 23 || minute > 59 || second > 59 {
		return time.Time{}, fmt.Errorf("%w: GeneralizedTime component out of range", ErrMalformedDER)
	}
	result := time.Date(year, month, day, hour, minute, second, nanos, time.UTC)
	if result.Year() != year || int(result.Month()) != int(month) || result.Day() != day {
		return time.Time{}, fmt.Errorf("%w: invalid GeneralizedTime calendar date", ErrMalformedDER)
	}
	return result, nil
}

func atoiDigits(s string) int {
	value := 0
	for i := 0; i < len(s); i++ {
		value = value*10 + int(s[i]-'0')
	}
	return value
}
