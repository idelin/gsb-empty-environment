package dnssec

import (
	"encoding/binary"
	"fmt"
)

// DNS wire type and class constants used by the verification package.
const (
	TypeA          uint16 = 1
	TypeNS         uint16 = 2
	TypeCNAME      uint16 = 5
	TypeSOA        uint16 = 6
	TypePTR        uint16 = 12
	TypeMX         uint16 = 15
	TypeTXT        uint16 = 16
	TypeAAAA       uint16 = 28
	TypeSRV        uint16 = 33
	TypeDS         uint16 = 43
	TypeRRSIG      uint16 = 46
	TypeNSEC       uint16 = 47
	TypeDNSKEY     uint16 = 48
	TypeNSEC3      uint16 = 50
	TypeNSEC3PARAM uint16 = 51
	TypeOPT        uint16 = 41

	ClassIN uint16 = 1
)

// Header is the parsed 12-byte DNS message header.
type Header struct {
	ID      uint16
	Flags   uint16
	QR      bool
	Opcode  uint8
	AA      bool
	TC      bool
	RD      bool
	RA      bool
	Z       uint8
	RCode   uint8
	QDCount uint16
	ANCount uint16
	NSCount uint16
	ARCount uint16
}

// Question is a parsed DNS question.
type Question struct {
	Name     string
	NameWire []byte
	Type     uint16
	Class    uint16
}

// RR is a parsed DNS resource record. RData aliases Message.Data.
type RR struct {
	Name        string
	NameWire    []byte
	Type        uint16
	Class       uint16
	TTL         uint32
	RDLength    uint16
	RData       []byte
	RDataOffset int
	Offset      int
}

// Message is a parsed DNS wire response or request.
type Message struct {
	Data       []byte
	Header     Header
	Questions  []Question
	Answer     []RR
	Authority  []RR
	Additional []RR
}

// ParseMessage parses a complete DNS wire message. The input is copied so that
// later caller mutation cannot change the parsed security-relevant bytes.
func ParseMessage(raw []byte) (*Message, error) {
	if len(raw) < 12 {
		return nil, fmt.Errorf("%w: message is shorter than 12 bytes", ErrMalformedMessage)
	}
	data := append([]byte(nil), raw...)
	message := &Message{Data: data}

	message.Header.ID = binary.BigEndian.Uint16(data[0:2])
	flags := binary.BigEndian.Uint16(data[2:4])
	message.Header.Flags = flags
	message.Header.QR = flags&0x8000 != 0
	message.Header.Opcode = uint8((flags >> 11) & 0x0f)
	message.Header.AA = flags&0x0400 != 0
	message.Header.TC = flags&0x0200 != 0
	message.Header.RD = flags&0x0100 != 0
	message.Header.RA = flags&0x0080 != 0
	message.Header.Z = uint8((flags >> 4) & 0x07)
	message.Header.RCode = uint8(flags & 0x0f)
	message.Header.QDCount = binary.BigEndian.Uint16(data[4:6])
	message.Header.ANCount = binary.BigEndian.Uint16(data[6:8])
	message.Header.NSCount = binary.BigEndian.Uint16(data[8:10])
	message.Header.ARCount = binary.BigEndian.Uint16(data[10:12])

	pos := 12
	var err error
	message.Questions, pos, err = parseQuestions(data, pos, int(message.Header.QDCount))
	if err != nil {
		return nil, err
	}
	message.Answer, pos, err = parseRRs(data, pos, int(message.Header.ANCount))
	if err != nil {
		return nil, err
	}
	message.Authority, pos, err = parseRRs(data, pos, int(message.Header.NSCount))
	if err != nil {
		return nil, err
	}
	message.Additional, pos, err = parseRRs(data, pos, int(message.Header.ARCount))
	if err != nil {
		return nil, err
	}
	if pos != len(data) {
		return nil, fmt.Errorf("%w: %d trailing bytes after declared sections", ErrMalformedMessage, len(data)-pos)
	}
	return message, nil
}

func parseQuestions(data []byte, pos int, count int) ([]Question, int, error) {
	questions := make([]Question, 0, count)
	for index := 0; index < count; index++ {
		nameRaw, nameEnd, err := ParseName(data, pos)
		if err != nil {
			return nil, 0, fmt.Errorf("question %d: %w", index, err)
		}
		if nameEnd+4 > len(data) {
			return nil, 0, fmt.Errorf("question %d: %w", index, ErrTruncated)
		}
		question := Question{
			Name:     NameToPresentation(nameRaw),
			NameWire: CanonicalNameWire(nameRaw),
			Type:     binary.BigEndian.Uint16(data[nameEnd : nameEnd+2]),
			Class:    binary.BigEndian.Uint16(data[nameEnd+2 : nameEnd+4]),
		}
		questions = append(questions, question)
		pos = nameEnd + 4
	}
	return questions, pos, nil
}

func parseRRs(data []byte, pos int, count int) ([]RR, int, error) {
	records := make([]RR, 0, count)
	for index := 0; index < count; index++ {
		record, next, err := ParseRR(data, pos)
		if err != nil {
			return nil, 0, fmt.Errorf("RR %d at offset %d: %w", index, pos, err)
		}
		records = append(records, record)
		pos = next
	}
	return records, pos, nil
}

// ParseRR parses one complete RR at pos.
func ParseRR(data []byte, pos int) (RR, int, error) {
	start := pos
	nameRaw, nameEnd, err := ParseName(data, pos)
	if err != nil {
		return RR{}, 0, err
	}
	if nameEnd+10 > len(data) {
		return RR{}, 0, fmt.Errorf("%w: RR fixed header", ErrTruncated)
	}
	record := RR{
		Name:        NameToPresentation(nameRaw),
		NameWire:    CanonicalNameWire(nameRaw),
		Type:        binary.BigEndian.Uint16(data[nameEnd : nameEnd+2]),
		Class:       binary.BigEndian.Uint16(data[nameEnd+2 : nameEnd+4]),
		TTL:         binary.BigEndian.Uint32(data[nameEnd+4 : nameEnd+8]),
		RDLength:    binary.BigEndian.Uint16(data[nameEnd+8 : nameEnd+10]),
		Offset:      start,
		RDataOffset: nameEnd + 10,
	}
	rdataEnd := record.RDataOffset + int(record.RDLength)
	if rdataEnd > len(data) || rdataEnd < record.RDataOffset {
		return RR{}, 0, fmt.Errorf("%w: RDATA length %d", ErrTruncated, record.RDLength)
	}
	record.RData = data[record.RDataOffset:rdataEnd]
	return record, rdataEnd, nil
}

// ParseName safely expands a possibly compressed DNS name at start.
// It returns the expanded raw-case wire name and the offset immediately after
// the name field as it appears at start (which is after a compression pointer
// when the first field is a pointer).
func ParseName(data []byte, start int) ([]byte, int, error) {
	if start < 0 || start >= len(data) {
		return nil, 0, fmt.Errorf("%w: name offset %d", ErrTruncated, start)
	}

	expanded := make([]byte, 0, MaxNameWireLength+1)
	pos := start
	fieldEnd := -1
	visitedPointers := make(map[int]struct{})

	for {
		if pos >= len(data) {
			return nil, 0, fmt.Errorf("%w: name at %d", ErrTruncated, start)
		}
		length := int(data[pos])
		if length == 0 {
			expanded = append(expanded, 0)
			pos++
			if fieldEnd < 0 {
				fieldEnd = pos
			}
			if len(expanded) > MaxNameWireLength {
				return nil, 0, ErrNameTooLong
			}
			return expanded, fieldEnd, nil
		}

		if length&0xc0 == 0xc0 {
			if pos+1 >= len(data) {
				return nil, 0, fmt.Errorf("%w: compression pointer at %d", ErrTruncated, pos)
			}
			pointer := int(binary.BigEndian.Uint16(data[pos:pos+2]) & 0x3fff)
			pointerPosition := pos
			if pointer >= pointerPosition {
				return nil, 0, fmt.Errorf("%w: pointer %d at %d", ErrPointerForward, pointer, pointerPosition)
			}
			if _, seen := visitedPointers[pointer]; seen {
				return nil, 0, fmt.Errorf("%w: pointer target %d", ErrCompressionLoop, pointer)
			}
			visitedPointers[pointer] = struct{}{}
			if fieldEnd < 0 {
				fieldEnd = pos + 2
			}
			pos = pointer
			continue
		}

		if length > 63 {
			return nil, 0, fmt.Errorf("%w: label length %d", ErrInvalidName, length)
		}
		if pos+1+length > len(data) {
			return nil, 0, fmt.Errorf("%w: label at %d", ErrTruncated, pos)
		}
		expanded = append(expanded, data[pos:pos+1+length]...)
		if len(expanded) > MaxNameWireLength {
			return nil, 0, ErrNameTooLong
		}
		pos += 1 + length
	}
}

// QuestionsByName returns questions matching a canonical name and optional type.
func (m *Message) QuestionsByName(name []byte, qtype uint16) []Question {
	var matched []Question
	for _, question := range m.Questions {
		if !EqualCanonicalName(question.NameWire, name) {
			continue
		}
		if qtype != 0 && question.Type != qtype {
			continue
		}
		matched = append(matched, question)
	}
	return matched
}

// AllRecords returns Answer, Authority, and Additional records in section order.
func (m *Message) AllRecords() []RR {
	total := len(m.Answer) + len(m.Authority) + len(m.Additional)
	records := make([]RR, 0, total)
	records = append(records, m.Answer...)
	records = append(records, m.Authority...)
	records = append(records, m.Additional...)
	return records
}
