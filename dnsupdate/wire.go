// Package dnsupdate implements an in-memory authoritative DNS zone with an
// RFC 2136 dynamic UPDATE transaction engine.
//
// The package only depends on the Go standard library. It provides:
//
//   - A self-contained DNS wire codec (message, question and resource record
//     encoding/decoding, including name compression) for OPCODE=5 UPDATE
//     messages (RFC 2136 section 2).
//   - An in-memory zone store that evaluates the five RFC 2136 section 3.2
//     prerequisite forms, performs the section 3.5 prescan and executes the
//     four update operations atomically (all-or-nothing).
//   - RFC 1982 serial arithmetic and RFC 1995 IXFR change-set generation.
package dnsupdate

import (
	"errors"
	"strings"
)

// Standard DNS classes.
const (
	ClassIN   uint16 = 1
	ClassNONE uint16 = 254
	ClassANY  uint16 = 255
)

// Resource record types used by the engine.
const (
	TypeNone  uint16 = 0
	TypeA     uint16 = 1
	TypeNS    uint16 = 2
	TypeCNAME uint16 = 5
	TypeSOA   uint16 = 6
	TypePTR   uint16 = 12
	TypeMX    uint16 = 15
	TypeTXT   uint16 = 16
	TypeAAAA  uint16 = 28
	TypeSRV   uint16 = 33
	TypeIXFR  uint16 = 251
	TypeAXFR  uint16 = 252
	TypeANY   uint16 = 255
)

// Opcodes.
const (
	OpcodeQuery  uint8 = 0
	OpcodeUpdate uint8 = 5
)

// Response codes (RFC 1035 / RFC 2136 section 2).
const (
	RcodeNoError  uint8 = 0
	RcodeFormErr  uint8 = 1
	RcodeServFail uint8 = 2
	RcodeNXDomain uint8 = 3
	RcodeNotImpl  uint8 = 4
	RcodeRefused  uint8 = 5
	RcodeYXDomain uint8 = 6
	RcodeYXRrset  uint8 = 7
	RcodeNXRrset  uint8 = 8
	RcodeNotZone  uint8 = 10
)

// MaxMessageSize is the largest UPDATE message accepted on the wire.
const MaxMessageSize = 65535

// Header mirrors the fixed 12-octet DNS message header.
type Header struct {
	ID      uint16
	Flags   uint16
	QDCount uint16
	ANCount uint16
	NSCount uint16
	ARCount uint16
}

// Opcode extracts the 4-bit OPCODE field.
func (h Header) Opcode() uint8 {
	return uint8((h.Flags >> 11) & 0x0f)
}

// SetOpcode writes the 4-bit OPCODE field.
func (h *Header) SetOpcode(op uint8) {
	h.Flags = (h.Flags &^ uint16(0x0f<<11)) | uint16(op&0x0f)<<11
}

// QR reports whether the message is a response.
func (h Header) QR() bool { return h.Flags&0x8000 != 0 }

// SetQR toggles the response bit.
func (h *Header) SetQR(qr bool) {
	if qr {
		h.Flags |= 0x8000
	} else {
		h.Flags &^= 0x8000
	}
}

// Rcode extracts the 4-bit RCODE field.
func (h Header) Rcode() uint8 {
	return uint8(h.Flags & 0x0f)
}

// SetRcode writes the 4-bit RCODE field.
func (h *Header) SetRcode(rc uint8) {
	h.Flags = (h.Flags &^ uint16(0x0f)) | uint16(rc&0x0f)
}

// Question is a single question section entry.
type Question struct {
	Name  string
	Type  uint16
	Class uint16
}

// RR is a single resource record. RData holds canonical, uncompressed bytes;
// embedded domain names inside RData are stored as absolute wire names
// (never compression pointers).
type RR struct {
	Name  string
	Type  uint16
	Class uint16
	TTL   uint32
	RData []byte
}

// Message is a decoded DNS message. For UPDATE messages (RFC 2136 section 2)
// Questions holds the Zone section, Answers the Prerequisite section and
// Authorities the Update section. Additionals is parsed but ignored by the
// transaction engine (no TSIG support).
type Message struct {
	Header      Header
	Questions   []Question
	Answers     []RR
	Authorities []RR
	Additionals []RR
}

// Zone returns the single zone section question of an UPDATE message.
func (m *Message) Zone() (Question, bool) {
	if len(m.Questions) != 1 {
		return Question{}, false
	}
	return m.Questions[0], true
}

// Prerequisites returns the Prerequisite section RRs.
func (m *Message) Prerequisites() []RR { return m.Answers }

// Updates returns the Update section RRs.
func (m *Message) Updates() []RR { return m.Authorities }

// Response builds a response header for the message carrying the supplied
// rcode. Count fields are zeroed: UPDATE responses never echo sections.
func (m *Message) Response(rcode uint8) *Message {
	hdr := m.Header
	hdr.SetQR(true)
	hdr.SetRcode(rcode)
	hdr.QDCount = 0
	hdr.ANCount = 0
	hdr.NSCount = 0
	hdr.ARCount = 0
	return &Message{Header: hdr}
}

// ErrWire is returned for malformed DNS wire data.
var ErrWire = errors.New("dnsupdate: malformed DNS message")

// canonicalName lower-cases and normalizes a domain name to an absolute form
// ending in a single dot. The root zone is ".".
func canonicalName(name string) string {
	n := strings.ToLower(strings.TrimSpace(name))
	if n == "" || n == "." {
		return "."
	}
	if !strings.HasSuffix(n, ".") {
		n += "."
	}
	return n
}

// nameLabels splits an absolute (or relative) name into its labels. The root
// name yields nil.
func nameLabels(name string) []string {
	name = strings.TrimSuffix(name, ".")
	if name == "" {
		return nil
	}
	return strings.Split(name, ".")
}

// unpackName decodes a wire-format domain name starting at off. Compression
// pointers are followed. The returned name is canonical (lower-case,
// absolute).
func unpackName(msg []byte, off int) (string, int, error) {
	// First pass: walk the (possibly pointer) chain and collect label runs.
	// chainOff holds every absolute position visited so pointer loops are
	// detected.
	pos := off
	end := off
	chain := map[int]bool{}
	var runs [][]byte
	for {
		if pos < 0 || pos >= len(msg) {
			return "", 0, ErrWire
		}
		if chain[pos] {
			return "", 0, ErrWire
		}
		chain[pos] = true
		b := msg[pos]
		if b == 0 {
			// Root label terminates the walk.
			if end == off {
				end = pos + 1
			}
			break
		}
		if b&0xc0 == 0xc0 {
			if pos+1 >= len(msg) {
				return "", 0, ErrWire
			}
			if end == off {
				end = pos + 2
			}
			pos = int(b&0x3f)<<8 | int(msg[pos+1])
			continue
		}
		if b&0xc0 != 0 {
			return "", 0, ErrWire
		}
		l := int(b)
		if l > 63 || pos+1+l > len(msg) {
			return "", 0, ErrWire
		}
		runs = append(runs, msg[pos+1:pos+1+l])
		pos += 1 + l
		if len(runs) > 127 {
			return "", 0, ErrWire
		}
	}
	if len(runs) == 0 {
		return ".", end, nil
	}
	var b strings.Builder
	for _, run := range runs {
		b.WriteString(strings.ToLower(string(run)))
		b.WriteByte('.')
	}
	if b.Len() > 255 {
		return "", 0, ErrWire
	}
	return b.String(), end, nil
}

// packName appends a domain name to buf honoring a compression table. The
// table maps canonical names to their first absolute offset in buf.
func packName(buf []byte, name string, comp map[string]int) ([]byte, error) {
	name = canonicalName(name)
	labels := nameLabels(name)
	if len(labels) == 0 {
		return append(buf, 0), nil
	}
	total := 1
	for _, l := range labels {
		if len(l) == 0 || len(l) > 63 {
			return nil, ErrWire
		}
		total += 1 + len(l)
	}
	if total > 255 {
		return nil, ErrWire
	}
	pos := 0
	for pos < len(labels) {
		suffix := strings.Join(labels[pos:], ".") + "."
		if ptr, ok := comp[suffix]; ok && ptr < 0x4000 {
			return append(buf, byte(0xc0|(ptr>>8)), byte(ptr&0xff)), nil
		}
		if comp != nil {
			comp[suffix] = len(buf)
		}
		buf = append(buf, byte(len(labels[pos])))
		buf = append(buf, labels[pos]...)
		pos++
	}
	return append(buf, 0), nil
}

// encodeNameRaw appends an uncompressed absolute wire name.
func encodeNameRaw(buf []byte, name string) ([]byte, error) {
	return packName(buf, name, nil)
}

// unpackStandaloneName decodes a domain name inside an RDATA fragment whose
// first byte is at base 0. It is intentionally simpler than unpackName:
// canonical RDATA never contains compression pointers, so a 0xc0 lead byte is
// treated as malformed rather than as a message-relative pointer.
func unpackStandaloneName(raw []byte, off int) (string, int, error) {
	var labels []string
	pos := off
	for {
		if pos >= len(raw) {
			return "", 0, ErrWire
		}
		b := raw[pos]
		if b == 0 {
			pos++
			if len(labels) == 0 {
				return ".", pos, nil
			}
			return strings.ToLower(strings.Join(labels, ".")) + ".", pos, nil
		}
		if b&0xc0 != 0 {
			return "", 0, ErrWire
		}
		l := int(b)
		if l > 63 || pos+1+l > len(raw) {
			return "", 0, ErrWire
		}
		labels = append(labels, string(raw[pos+1:pos+1+l]))
		pos += 1 + l
		if len(labels) > 127 {
			return "", 0, ErrWire
		}
	}
}

func putU16(b []byte, v uint16) {
	b[0] = byte(v >> 8)
	b[1] = byte(v)
}

func putU32(b []byte, v uint32) {
	b[0] = byte(v >> 24)
	b[1] = byte(v >> 16)
	b[2] = byte(v >> 8)
	b[3] = byte(v)
}

func u16At(msg []byte, off int) (uint16, int, error) {
	if off+2 > len(msg) {
		return 0, 0, ErrWire
	}
	return uint16(msg[off])<<8 | uint16(msg[off+1]), off + 2, nil
}

func u32At(msg []byte, off int) (uint32, int, error) {
	if off+4 > len(msg) {
		return 0, 0, ErrWire
	}
	v := uint32(msg[off])<<24 | uint32(msg[off+1])<<16 |
		uint32(msg[off+2])<<8 | uint32(msg[off+3])
	return v, off + 4, nil
}

// Unpack parses a complete DNS message from wire data.
func Unpack(wire []byte) (*Message, error) {
	if len(wire) < 12 {
		return nil, ErrWire
	}
	m := &Message{}
	m.Header.ID = uint16(wire[0])<<8 | uint16(wire[1])
	m.Header.Flags = uint16(wire[2])<<8 | uint16(wire[3])
	m.Header.QDCount = uint16(wire[4])<<8 | uint16(wire[5])
	m.Header.ANCount = uint16(wire[6])<<8 | uint16(wire[7])
	m.Header.NSCount = uint16(wire[8])<<8 | uint16(wire[9])
	m.Header.ARCount = uint16(wire[10])<<8 | uint16(wire[11])

	off := 12
	var err error
	for i := 0; i < int(m.Header.QDCount); i++ {
		var q Question
		if q.Name, off, err = unpackName(wire, off); err != nil {
			return nil, err
		}
		if q.Type, off, err = u16At(wire, off); err != nil {
			return nil, err
		}
		if q.Class, off, err = u16At(wire, off); err != nil {
			return nil, err
		}
		m.Questions = append(m.Questions, q)
	}
	readRR := func() (RR, error) {
		var rr RR
		var e error
		if rr.Name, off, e = unpackName(wire, off); e != nil {
			return rr, e
		}
		if rr.Type, off, e = u16At(wire, off); e != nil {
			return rr, e
		}
		if rr.Class, off, e = u16At(wire, off); e != nil {
			return rr, e
		}
		if rr.TTL, off, e = u32At(wire, off); e != nil {
			return rr, e
		}
		var rdlen uint16
		if rdlen, off, e = u16At(wire, off); e != nil {
			return rr, e
		}
		if off+int(rdlen) > len(wire) {
			return rr, ErrWire
		}
		rr.RData, e = canonicalRData(wire, off, int(rdlen), rr.Type)
		if e != nil {
			return rr, e
		}
		off += int(rdlen)
		return rr, nil
	}
	for i := 0; i < int(m.Header.ANCount); i++ {
		rr, e := readRR()
		if e != nil {
			return nil, e
		}
		m.Answers = append(m.Answers, rr)
	}
	for i := 0; i < int(m.Header.NSCount); i++ {
		rr, e := readRR()
		if e != nil {
			return nil, e
		}
		m.Authorities = append(m.Authorities, rr)
	}
	for i := 0; i < int(m.Header.ARCount); i++ {
		rr, e := readRR()
		if e != nil {
			return nil, e
		}
		m.Additionals = append(m.Additionals, rr)
	}
	if off != len(wire) {
		return nil, ErrWire
	}
	return m, nil
}

// Pack serializes the message to wire format using name compression.
func (m *Message) Pack() ([]byte, error) {
	buf := make([]byte, 12)
	comp := map[string]int{}
	var err error
	for _, q := range m.Questions {
		if buf, err = packName(buf, q.Name, comp); err != nil {
			return nil, err
		}
		buf = append(buf, 0, 0, 0, 0)
		putU16(buf[len(buf)-4:], q.Type)
		putU16(buf[len(buf)-2:], q.Class)
	}
	packRRs := func(rrs []RR) error {
		for _, rr := range rrs {
			if buf, err = packName(buf, rr.Name, comp); err != nil {
				return err
			}
			buf = append(buf, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)
			putU16(buf[len(buf)-10:], rr.Type)
			putU16(buf[len(buf)-8:], rr.Class)
			putU32(buf[len(buf)-6:], rr.TTL)
			putU16(buf[len(buf)-2:], uint16(len(rr.RData)))
			buf = append(buf, rr.RData...)
		}
		return nil
	}
	if err = packRRs(m.Answers); err != nil {
		return nil, err
	}
	if err = packRRs(m.Authorities); err != nil {
		return nil, err
	}
	if err = packRRs(m.Additionals); err != nil {
		return nil, err
	}
	if len(buf) > MaxMessageSize {
		return nil, ErrWire
	}
	putU16(buf[4:], uint16(len(m.Questions)))
	putU16(buf[6:], uint16(len(m.Answers)))
	putU16(buf[8:], uint16(len(m.Authorities)))
	putU16(buf[10:], uint16(len(m.Additionals)))
	putU16(buf[0:], m.Header.ID)
	buf[2] = byte(m.Header.Flags >> 8)
	buf[3] = byte(m.Header.Flags)
	return buf, nil
}
