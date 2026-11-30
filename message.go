package dnssec

import (
	"crypto/sha1"
	"fmt"
	"net"
)

const dnsHeaderLen = 12

// Header is the RFC 1035 message header.
type Header struct {
	ID      uint16
	Flags   uint16
	QDCount uint16
	ANCount uint16
	NSCount uint16
	ARCount uint16
}

// Question is one DNS question.
type Question struct {
	Name  string
	Type  uint16
	Class uint16
}

// DSData is parsed DS RDATA.
type DSData struct {
	KeyTag     uint16
	Algorithm  uint8
	DigestType uint8
	Digest     []byte
}

// SOAData is parsed SOA RDATA.
type SOAData struct {
	MName   string
	RName   string
	Serial  uint32
	Refresh uint32
	Retry   uint32
	Expire  uint32
	Minimum uint32
}

// RRSIGData is parsed RRSIG RDATA.
type RRSIGData struct {
	TypeCovered uint16
	Algorithm   uint8
	Labels      uint8
	OriginalTTL uint32
	Expiration  uint32
	Inception   uint32
	KeyTag      uint16
	SignerName  string
	Signature   []byte
}

// ResourceRecord contains the common RFC 1035 fields, the exact RDATA octets,
// and parsed representations for the record types supported by this package.
type ResourceRecord struct {
	Name  string
	Type  uint16
	Class uint16
	TTL   uint32
	RData []byte

	A      net.IP
	AAAA   net.IP
	Target string
	DS     *DSData
	SOA    *SOAData
	RRSIG  *RRSIGData
	NSEC3  *NSEC3Record
}

// Message is a parsed DNS message.
type Message struct {
	Header      Header
	Questions   []Question
	Answers     []ResourceRecord
	Authorities []ResourceRecord
	Additionals []ResourceRecord
}

// ParseHeader parses the fixed 12-octet DNS header.
func ParseHeader(packet []byte) (Header, error) {
	if len(packet) < dnsHeaderLen {
		return Header{}, fmt.Errorf("%w: header needs %d octets", ErrTruncated, dnsHeaderLen)
	}
	return Header{
		ID:      readU16(packet, 0),
		Flags:   readU16(packet, 2),
		QDCount: readU16(packet, 4),
		ANCount: readU16(packet, 6),
		NSCount: readU16(packet, 8),
		ARCount: readU16(packet, 10),
	}, nil
}

// ParseMessage safely decodes a complete DNS message.  Names may contain
// backward compression pointers; the strict checks from DecodeName apply to
// every name, including names in CNAME, NS, SOA, and RRSIG RDATA.
func ParseMessage(packet []byte) (*Message, error) {
	h, err := ParseHeader(packet)
	if err != nil {
		return nil, err
	}
	// Every question needs at least a root name and four fixed octets.  Every
	// resource record needs at least a root owner and ten fixed octets.  This
	// check prevents a tiny attacker-controlled header from causing large
	// speculative allocations.
	minSize := int(h.QDCount)*5 +
		(int(h.ANCount)+int(h.NSCount)+int(h.ARCount))*11
	if minSize > len(packet)-dnsHeaderLen {
		return nil, fmt.Errorf("%w: header counts exceed packet size", ErrTruncated)
	}
	m := &Message{
		Header:      h,
		Questions:   make([]Question, 0, h.QDCount),
		Answers:     make([]ResourceRecord, 0, h.ANCount),
		Authorities: make([]ResourceRecord, 0, h.NSCount),
		Additionals: make([]ResourceRecord, 0, h.ARCount),
	}
	off := dnsHeaderLen

	for i := 0; i < int(h.QDCount); i++ {
		q, next, err := ParseQuestion(packet, off)
		if err != nil {
			return nil, fmt.Errorf("question %d: %w", i, err)
		}
		m.Questions = append(m.Questions, q)
		off = next
	}

	sections := []struct {
		name    string
		count   int
		records *[]ResourceRecord
	}{
		{"answer", int(h.ANCount), &m.Answers},
		{"authority", int(h.NSCount), &m.Authorities},
		{"additional", int(h.ARCount), &m.Additionals},
	}
	for _, section := range sections {
		for i := 0; i < section.count; i++ {
			rr, next, err := ParseResourceRecord(packet, off)
			if err != nil {
				return nil, fmt.Errorf("%s record %d: %w", section.name, i, err)
			}
			*section.records = append(*section.records, rr)
			off = next
		}
	}
	return m, nil
}

// UnpackMessage is an alias for ParseMessage.
func UnpackMessage(packet []byte) (*Message, error) { return ParseMessage(packet) }

// ParseQuestion decodes a question and returns the offset after it.
func ParseQuestion(packet []byte, offset int) (Question, int, error) {
	name, off, err := DecodeName(packet, offset)
	if err != nil {
		return Question{}, offset, err
	}
	if off+4 > len(packet) {
		return Question{}, offset, fmt.Errorf("%w: question fields", ErrTruncated)
	}
	return Question{
		Name:  name,
		Type:  readU16(packet, off),
		Class: readU16(packet, off+2),
	}, off + 4, nil
}

// ParseResourceRecord decodes one resource record and returns the offset
// after it.
func ParseResourceRecord(packet []byte, offset int) (ResourceRecord, int, error) {
	name, off, err := DecodeName(packet, offset)
	if err != nil {
		return ResourceRecord{}, offset, err
	}
	if off+10 > len(packet) {
		return ResourceRecord{}, offset, fmt.Errorf("%w: resource record header", ErrTruncated)
	}
	rr := ResourceRecord{
		Name:  name,
		Type:  readU16(packet, off),
		Class: readU16(packet, off+2),
		TTL:   readU32(packet, off+4),
	}
	rdLen := int(readU16(packet, off+8))
	rdStart := off + 10
	rdEnd := rdStart + rdLen
	if rdEnd < rdStart || rdEnd > len(packet) {
		return ResourceRecord{}, offset, fmt.Errorf("%w: RDATA length %d", ErrTruncated, rdLen)
	}
	rr.RData = append([]byte(nil), packet[rdStart:rdEnd]...)

	if err := parseRData(packet, rdStart, rdEnd, &rr); err != nil {
		return ResourceRecord{}, offset, fmt.Errorf("%w: type %d: %w", ErrMalformedRecord, rr.Type, err)
	}
	return rr, rdEnd, nil
}

func parseRData(packet []byte, start, end int, rr *ResourceRecord) error {
	switch rr.Type {
	case TypeA:
		if end-start != 4 {
			return fmt.Errorf("A RDATA length %d", end-start)
		}
		rr.A = net.IP(append([]byte(nil), packet[start:end]...))

	case TypeAAAA:
		if end-start != 16 {
			return fmt.Errorf("AAAA RDATA length %d", end-start)
		}
		rr.AAAA = net.IP(append([]byte(nil), packet[start:end]...))

	case TypeCNAME, TypeNS:
		target, next, err := DecodeName(packet, start)
		if err != nil {
			return err
		}
		if next != end {
			return fmt.Errorf("name RDATA has %d trailing octets", end-next)
		}
		rr.Target = target

	case TypeSOA:
		mname, off, err := DecodeName(packet, start)
		if err != nil {
			return err
		}
		rname, off, err := DecodeName(packet, off)
		if err != nil {
			return err
		}
		if end-off != 20 {
			return fmt.Errorf("SOA numeric fields length %d", end-off)
		}
		rr.SOA = &SOAData{
			MName:   mname,
			RName:   rname,
			Serial:  readU32(packet, off),
			Refresh: readU32(packet, off+4),
			Retry:   readU32(packet, off+8),
			Expire:  readU32(packet, off+12),
			Minimum: readU32(packet, off+16),
		}

	case TypeDS:
		if end-start < 5 {
			return fmt.Errorf("short DS RDATA")
		}
		rr.DS = &DSData{
			KeyTag:     readU16(packet, start),
			Algorithm:  packet[start+2],
			DigestType: packet[start+3],
			Digest:     append([]byte(nil), packet[start+4:end]...),
		}

	case TypeRRSIG:
		if end-start < 19 {
			return fmt.Errorf("short RRSIG RDATA")
		}
		rr.RRSIG = &RRSIGData{
			TypeCovered: readU16(packet, start),
			Algorithm:   packet[start+2],
			Labels:      packet[start+3],
			OriginalTTL: readU32(packet, start+4),
			Expiration:  readU32(packet, start+8),
			Inception:   readU32(packet, start+12),
			KeyTag:      readU16(packet, start+16),
		}
		signer, off, err := DecodeName(packet, start+18)
		if err != nil {
			return err
		}
		if off >= end {
			return fmt.Errorf("RRSIG has no signature")
		}
		rr.RRSIG.SignerName = signer
		rr.RRSIG.Signature = append([]byte(nil), packet[off:end]...)

	case TypeNSEC3:
		nsec3, err := ParseNSEC3(packet[start:end])
		if err != nil {
			return err
		}
		nsec3.Owner = rr.Name
		ownerHash, err := DecodeNSEC3OwnerHash(rr.Name)
		if err != nil {
			return err
		}
		if nsec3.HashAlgorithm == 1 && len(ownerHash) != sha1.Size {
			return fmt.Errorf("NSEC3 SHA-1 owner hash length %d", len(ownerHash))
		}
		nsec3.OwnerHash = ownerHash
		rr.NSEC3 = nsec3
	}
	return nil
}

// NSEC3RecordsFromRRs extracts NSEC3 records from a resource-record slice.
// It does not enforce parameter consistency; pass the result to NewNSEC3Set
// before using it for validation.
func NSEC3RecordsFromRRs(rrs []ResourceRecord) ([]NSEC3Record, error) {
	out := make([]NSEC3Record, 0)
	for i := range rrs {
		rr := &rrs[i]
		if rr.Type != TypeNSEC3 {
			continue
		}
		var record *NSEC3Record
		if rr.NSEC3 != nil {
			copyRecord := cloneNSEC3Record(*rr.NSEC3)
			record = &copyRecord
		} else {
			parsed, err := ParseNSEC3(rr.RData)
			if err != nil {
				return nil, fmt.Errorf("NSEC3 record %d: %w", i, err)
			}
			record = parsed
		}
		if record.Owner == "" {
			record.Owner = rr.Name
		}
		if len(record.OwnerHash) == 0 {
			ownerHash, err := DecodeNSEC3OwnerHash(record.Owner)
			if err != nil {
				return nil, fmt.Errorf("NSEC3 record %d: %w", i, err)
			}
			record.OwnerHash = ownerHash
		}
		out = append(out, *record)
	}
	return out, nil
}

// NSEC3Records extracts all NSEC3 records from every message section.
func (m *Message) NSEC3Records() ([]NSEC3Record, error) {
	if m == nil {
		return nil, fmt.Errorf("%w: nil message", ErrMalformedMessage)
	}
	all := make([]ResourceRecord, 0, len(m.Answers)+len(m.Authorities)+len(m.Additionals))
	all = append(all, m.Answers...)
	all = append(all, m.Authorities...)
	all = append(all, m.Additionals...)
	return NSEC3RecordsFromRRs(all)
}

// NSEC3SetFromRRs extracts NSEC3 records and enforces one consistent
// algorithm, iteration count, and salt across the set.
func NSEC3SetFromRRs(rrs []ResourceRecord, maxIterations uint16) (*NSEC3Set, error) {
	records, err := NSEC3RecordsFromRRs(rrs)
	if err != nil {
		return nil, err
	}
	return NewNSEC3Set(records, maxIterations)
}

// ParseNSEC3Set is an alias for NSEC3SetFromRRs.
func ParseNSEC3Set(rrs []ResourceRecord, maxIterations uint16) (*NSEC3Set, error) {
	return NSEC3SetFromRRs(rrs, maxIterations)
}

// PackMessage encodes a DNS message with RFC 1035 name compression.
func PackMessage(m *Message) ([]byte, error) {
	if m == nil {
		return nil, fmt.Errorf("%w: nil message", ErrMalformedMessage)
	}
	if len(m.Questions) > 65535 || len(m.Answers) > 65535 ||
		len(m.Authorities) > 65535 || len(m.Additionals) > 65535 {
		return nil, fmt.Errorf("%w: too many records", ErrMalformedMessage)
	}

	p := &messagePacker{
		buf:   make([]byte, dnsHeaderLen, 512),
		names: make(map[string]int),
	}
	writeU16At(p.buf, 0, m.Header.ID)
	writeU16At(p.buf, 2, m.Header.Flags)
	writeU16At(p.buf, 4, uint16(len(m.Questions)))
	writeU16At(p.buf, 6, uint16(len(m.Answers)))
	writeU16At(p.buf, 8, uint16(len(m.Authorities)))
	writeU16At(p.buf, 10, uint16(len(m.Additionals)))

	for i := range m.Questions {
		q := &m.Questions[i]
		name, err := ParseName(q.Name)
		if err != nil {
			return nil, fmt.Errorf("question %d: %w", i, err)
		}
		if err := p.addName(name, true); err != nil {
			return nil, err
		}
		p.addU16(q.Type)
		p.addU16(q.Class)
	}
	for _, section := range [][]ResourceRecord{m.Answers, m.Authorities, m.Additionals} {
		for i := range section {
			if err := p.addRR(&section[i]); err != nil {
				return nil, err
			}
		}
	}
	if len(p.buf) > 65535 {
		return nil, fmt.Errorf("%w: message is %d octets", ErrMalformedMessage, len(p.buf))
	}
	return p.buf, nil
}

// Pack is an alias for PackMessage.
func (m *Message) Pack() ([]byte, error) { return PackMessage(m) }

type messagePacker struct {
	buf   []byte
	names map[string]int
}

func (p *messagePacker) addName(name Name, compress bool) error {
	if !compress {
		wire, err := name.Wire()
		if err != nil {
			return err
		}
		p.buf = append(p.buf, wire...)
		return nil
	}
	for i := 0; i < len(name.labels); i++ {
		suffix := Name{labels: name.labels[i:]}
		key := suffix.Canonical().String()
		if offset, ok := p.names[key]; ok && offset <= 0x3fff {
			p.addU16(0xc000 | uint16(offset))
			return nil
		}
		if len(p.buf) <= 0x3fff {
			p.names[key] = len(p.buf)
		}
		label := name.labels[i]
		p.buf = append(p.buf, byte(len(label)))
		p.buf = append(p.buf, label...)
	}
	p.buf = append(p.buf, 0)
	return nil
}

func (p *messagePacker) addRR(rr *ResourceRecord) error {
	name, err := ParseName(rr.Name)
	if err != nil {
		return err
	}
	if err := p.addName(name, true); err != nil {
		return err
	}
	p.addU16(rr.Type)
	p.addU16(rr.Class)
	p.addU32(rr.TTL)
	lengthAt := len(p.buf)
	p.addU16(0)
	rdataStart := len(p.buf)

	switch rr.Type {
	case TypeA:
		if rr.A != nil {
			ip := rr.A.To4()
			if ip == nil {
				return fmt.Errorf("%w: invalid A address", ErrMalformedRecord)
			}
			p.buf = append(p.buf, ip...)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeAAAA:
		if rr.AAAA != nil {
			ip := rr.AAAA.To16()
			if ip == nil {
				return fmt.Errorf("%w: invalid AAAA address", ErrMalformedRecord)
			}
			p.buf = append(p.buf, ip...)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeCNAME, TypeNS:
		if rr.Target != "" {
			target, err := ParseName(rr.Target)
			if err != nil {
				return err
			}
			if err := p.addName(target, true); err != nil {
				return err
			}
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeSOA:
		if rr.SOA != nil {
			mname, err := ParseName(rr.SOA.MName)
			if err != nil {
				return err
			}
			rname, err := ParseName(rr.SOA.RName)
			if err != nil {
				return err
			}
			if err := p.addName(mname, true); err != nil {
				return err
			}
			if err := p.addName(rname, true); err != nil {
				return err
			}
			p.addU32(rr.SOA.Serial)
			p.addU32(rr.SOA.Refresh)
			p.addU32(rr.SOA.Retry)
			p.addU32(rr.SOA.Expire)
			p.addU32(rr.SOA.Minimum)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeDS:
		if rr.DS != nil {
			p.addU16(rr.DS.KeyTag)
			p.buf = append(p.buf, rr.DS.Algorithm, rr.DS.DigestType)
			p.buf = append(p.buf, rr.DS.Digest...)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeRRSIG:
		if rr.RRSIG != nil {
			signer, err := ParseName(rr.RRSIG.SignerName)
			if err != nil {
				return err
			}
			p.addU16(rr.RRSIG.TypeCovered)
			p.buf = append(p.buf, rr.RRSIG.Algorithm, rr.RRSIG.Labels)
			p.addU32(rr.RRSIG.OriginalTTL)
			p.addU32(rr.RRSIG.Expiration)
			p.addU32(rr.RRSIG.Inception)
			p.addU16(rr.RRSIG.KeyTag)
			if err := p.addName(signer, false); err != nil {
				return err
			}
			p.buf = append(p.buf, rr.RRSIG.Signature...)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	case TypeNSEC3:
		if rr.NSEC3 != nil {
			rdata, err := MarshalNSEC3RData(rr.NSEC3)
			if err != nil {
				return err
			}
			p.buf = append(p.buf, rdata...)
		} else {
			p.buf = append(p.buf, rr.RData...)
		}
	default:
		p.buf = append(p.buf, rr.RData...)
	}

	rdataLen := len(p.buf) - rdataStart
	if rdataLen > 65535 {
		return fmt.Errorf("%w: RDATA length %d", ErrMalformedRecord, rdataLen)
	}
	writeU16At(p.buf, lengthAt, uint16(rdataLen))
	return nil
}

func (p *messagePacker) addU16(v uint16) {
	p.buf = append(p.buf, byte(v>>8), byte(v))
}

func (p *messagePacker) addU32(v uint32) {
	p.buf = append(p.buf, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

func readU16(data []byte, off int) uint16 {
	return uint16(data[off])<<8 | uint16(data[off+1])
}

func readU32(data []byte, off int) uint32 {
	return uint32(data[off])<<24 |
		uint32(data[off+1])<<16 |
		uint32(data[off+2])<<8 |
		uint32(data[off+3])
}

func writeU16At(data []byte, off int, v uint16) {
	data[off] = byte(v >> 8)
	data[off+1] = byte(v)
}

func cloneNSEC3Record(in NSEC3Record) NSEC3Record {
	out := in
	out.OwnerHash = append([]byte(nil), in.OwnerHash...)
	out.Salt = append([]byte(nil), in.Salt...)
	out.NextHash = append([]byte(nil), in.NextHash...)
	out.Types = append([]uint16(nil), in.Types...)
	out.TypeBitmap = append([]byte(nil), in.TypeBitmap...)
	return out
}

// EqualName reports case-insensitive equality for two presentation names.
func EqualName(a, b string) bool {
	na, err := ParseName(a)
	if err != nil {
		return false
	}
	nb, err := ParseName(b)
	if err != nil {
		return false
	}
	return na.Equal(nb)
}
