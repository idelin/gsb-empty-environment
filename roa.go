package bgpsec

import (
	"encoding/binary"
	"fmt"
)

// ROAState is the RFC 6811 Route Origin Validation state for a prefix/ASN.
type ROAState int

const (
	// ROANotFound means no ROA covers the prefix (RFC 6811 "NotFound"/Unknown).
	ROANotFound ROAState = iota
	// ROAValid means a ROA authorizes the origin AS and the prefix length.
	ROAValid
	// ROAInvalid means a covering ROA exists but the origin AS or the
	// announced prefix length (beyond maxLength) is not authorized.
	ROAInvalid
)

// String returns the canonical ROV state name.
func (s ROAState) String() string {
	switch s {
	case ROAValid:
		return "Valid"
	case ROAInvalid:
		return "Invalid"
	default:
		return "NotFound"
	}
}

// ROAEntry is one (prefix, maxLength, originASN) authorization triple.
type ROAEntry struct {
	AFI       uint16
	Prefix    Prefix
	MaxLength int
	OriginASN uint32
}

// ROAObject is a parsed DER RouteOriginAttestation (RFC 6482). A single ROA
// object carries one origin AS and one or more IP address blocks.
type ROAObject struct {
	Version int
	ASN     uint32
	Entries []ROAEntry
}

// ROAVerdict is the result of checking one route against a ROA table.
type ROAVerdict struct {
	State   ROAState
	Reason  string
	Matches []ROAEntry
}

// ROATable is an in-memory set of ROA authorization triples.
type ROATable struct {
	entries []ROAEntry
}

// NewROATable creates an empty ROA set.
func NewROATable() *ROATable { return &ROATable{} }

// AddObject flattens a parsed ROA object into the table.
func (t *ROATable) AddObject(o *ROAObject) {
	if t == nil || o == nil {
		return
	}
	for _, e := range o.Entries {
		e.OriginASN = o.ASN
		t.entries = append(t.entries, e)
	}
}

// AddROA parses a CIDR string and adds one authorization triple.
func (t *ROATable) AddROA(originASN uint32, prefixCIDR string, maxLength int) error {
	p, err := ParsePrefixString(prefixCIDR)
	if err != nil {
		return err
	}
	if maxLength < p.Bits {
		return rejectf(CodeROAParse, "ROA maxLength %d is smaller than prefix length %d", maxLength, p.Bits)
	}
	maxBits := 32
	if p.AFI == AFIIPv6 {
		maxBits = 128
	}
	if maxLength > maxBits {
		return rejectf(CodeROAParse, "ROA maxLength %d exceeds %d-bit address family", maxLength, maxBits)
	}
	t.entries = append(t.entries, ROAEntry{AFI: p.AFI, Prefix: p, MaxLength: maxLength, OriginASN: originASN})
	return nil
}

// Entries returns a copy of the table entries.
func (t *ROATable) Entries() []ROAEntry {
	if t == nil {
		return nil
	}
	out := make([]ROAEntry, len(t.entries))
	copy(out, t.entries)
	return out
}

// Check applies RFC 6811 route origin validation to an announced prefix and
// origin AS.
func (t *ROATable) Check(announced Prefix, originASN uint32) ROAVerdict {
	if t == nil {
		return ROAVerdict{State: ROANotFound, Reason: "no ROA table configured"}
	}
	var covering []ROAEntry
	valid := false
	var lengthViolation, asMismatch bool
	for _, e := range t.entries {
		if e.AFI != announced.AFI {
			continue
		}
		if !e.Prefix.Contains(announced) {
			continue
		}
		covering = append(covering, e)
		switch {
		case announced.Bits > e.MaxLength:
			lengthViolation = true
		case e.OriginASN != originASN:
			asMismatch = true
		default:
			valid = true
		}
	}
	if valid {
		return ROAVerdict{
			State:   ROAValid,
			Reason:  fmt.Sprintf("ROA authorizes %s maxLength %d for AS %d", announced.String(), maxOf(covering), originASN),
			Matches: covering,
		}
	}
	if len(covering) == 0 {
		return ROAVerdict{State: ROANotFound, Reason: "no ROA covers " + announced.String()}
	}
	reason := "ROA covers " + announced.String() + " but no entry authorizes this route"
	if lengthViolation {
		reason = fmt.Sprintf("prefix %s is more specific than ROA maxLength (sub-prefix hijack)", announced.String())
	} else if asMismatch {
		reason = fmt.Sprintf("origin AS %d does not match ROA origin AS for %s", originASN, announced.String())
	}
	return ROAVerdict{State: ROAInvalid, Reason: reason, Matches: covering}
}

func maxOf(entries []ROAEntry) int {
	m := 0
	for _, e := range entries {
		if e.MaxLength > m {
			m = e.MaxLength
		}
	}
	return m
}

// ParseROA decodes a strict DER-encoded RouteOriginAttestation (RFC 6482).
// The input is the ROA eContent (the CMS SignedData eContent in a deployed
// RPKI ROA object), not the surrounding CMS envelope.
func ParseROA(der []byte) (*ROAObject, error) {
	tag, content, total, err := derReadTLV(der, 0)
	if err != nil {
		return nil, err
	}
	if tag != derTagSequence {
		return nil, rejectf(CodeROAParse, "RouteOriginAttestation must be a SEQUENCE, got tag 0x%02x", tag)
	}
	if total != len(der) {
		return nil, rejectf(CodeROAParse, "RouteOriginAttestation has %d trailing bytes", len(der)-total)
	}

	obj := &ROAObject{Version: 0}
	cur := newDERCursor(content)
	sawASN := false
	for !cur.done() {
		item, err := cur.read()
		if err != nil {
			return nil, err
		}
		switch item.Tag {
		case derTagContext0Constructed:
			// version [0] EXPLICIT INTEGER DEFAULT 0.
			vc := newDERCursor(item.Content)
			vi, verr := vc.read()
			if verr != nil {
				return nil, verr
			}
			if vi.Tag != derTagInteger {
				return nil, rejectf(CodeROAParse, "ROA version must be INTEGER, got 0x%02x", vi.Tag)
			}
			v, err := derUint(vi.Content)
			if err != nil {
				return nil, err
			}
			obj.Version = int(v)
			if !vc.done() {
				return nil, rejectf(CodeROAParse, "ROA version wrapper has trailing bytes")
			}
		case derTagInteger:
			v, err := derUint(item.Content)
			if err != nil {
				return nil, err
			}
			obj.ASN = uint32(v)
			sawASN = true
		case derTagSequence:
			entries, err := parseIPAddrBlocks(item.Content)
			if err != nil {
				return nil, err
			}
			obj.Entries = append(obj.Entries, entries...)
		default:
			return nil, rejectf(CodeROAParse, "unexpected RouteOriginAttestation tag 0x%02x", item.Tag)
		}
	}
	if !sawASN {
		return nil, rejectf(CodeROAParse, "ROA missing asID")
	}
	if len(obj.Entries) == 0 {
		return nil, rejectf(CodeROAParse, "ROA contains no IP address blocks")
	}
	return obj, nil
}

// parseIPAddrBlocks decodes the SEQUENCE OF IPAddressFamily content.
func parseIPAddrBlocks(content []byte) ([]ROAEntry, error) {
	cur := newDERCursor(content)
	var entries []ROAEntry
	for !cur.done() {
		family, err := cur.read()
		if err != nil {
			return nil, err
		}
		if family.Tag != derTagSequence {
			return nil, rejectf(CodeROAParse, "IPAddressFamily must be SEQUENCE, got 0x%02x", family.Tag)
		}
		fe, err := parseIPAddressFamily(family.Content)
		if err != nil {
			return nil, err
		}
		entries = append(entries, fe...)
	}
	return entries, nil
}

func parseIPAddressFamily(content []byte) ([]ROAEntry, error) {
	cur := newDERCursor(content)
	afItem, err := cur.read()
	if err != nil {
		return nil, err
	}
	if afItem.Tag != derTagOctetString || len(afItem.Content) != 2 {
		return nil, rejectf(CodeROAParse, "addressFamily must be a 2-octet OCTET STRING")
	}
	afi := binary.BigEndian.Uint16(afItem.Content)
	if afi != AFIIPv4 && afi != AFIIPv6 {
		return nil, rejectf(CodeROAParse, "ROA addressFamily AFI %d is not IPv4(1)/IPv6(2)", afi)
	}
	choice, err := cur.read()
	if err != nil {
		return nil, err
	}
	if choice.Tag != derTagSequence {
		return nil, rejectf(CodeROAParse, "IPAddressChoice.addresses must be SEQUENCE, got 0x%02x", choice.Tag)
	}
	if !cur.done() {
		return nil, rejectf(CodeROAParse, "IPAddressFamily has trailing bytes")
	}
	ac := newDERCursor(choice.Content)
	var entries []ROAEntry
	for !ac.done() {
		ipItem, err := ac.read()
		if err != nil {
			return nil, err
		}
		if ipItem.Tag != derTagSequence {
			return nil, rejectf(CodeROAParse, "IPAddress must be SEQUENCE, got 0x%02x", ipItem.Tag)
		}
		e, err := parseIPAddress(ipItem.Content, afi)
		if err != nil {
			return nil, err
		}
		entries = append(entries, e)
	}
	if len(entries) == 0 {
		return nil, rejectf(CodeROAParse, "IPAddressFamily has no IPAddress entries")
	}
	return entries, nil
}

func parseIPAddress(content []byte, afi uint16) (ROAEntry, error) {
	cur := newDERCursor(content)
	prefixItem, err := cur.read()
	if err != nil {
		return ROAEntry{}, err
	}
	if prefixItem.Tag != derTagBitString {
		return ROAEntry{}, rejectf(CodeROAParse, "IPAddress.addressPrefix must be BIT STRING, got 0x%02x", prefixItem.Tag)
	}
	unused, data, err := derBitString(prefixItem.Content)
	if err != nil {
		return ROAEntry{}, err
	}
	bits := 8*len(data) - unused
	maxBits := 32
	if afi == AFIIPv6 {
		maxBits = 128
	}
	if bits <= 0 || bits > maxBits {
		return ROAEntry{}, rejectf(CodeROAParse, "ROA prefix length %d out of range for AFI %d", bits, afi)
	}
	lenItem, err := cur.read()
	if err != nil {
		return ROAEntry{}, err
	}
	if lenItem.Tag != derTagInteger {
		return ROAEntry{}, rejectf(CodeROAParse, "IPAddress.prefixLength must be INTEGER, got 0x%02x", lenItem.Tag)
	}
	maxLen64, err := derUint(lenItem.Content)
	if err != nil {
		return ROAEntry{}, err
	}
	maxLen := int(maxLen64)
	if maxLen < bits || maxLen > maxBits {
		return ROAEntry{}, rejectf(CodeROAParse, "ROA maxLength %d invalid for prefix /%d (AFI %d)", maxLen, bits, afi)
	}
	if !cur.done() {
		return ROAEntry{}, rejectf(CodeROAParse, "IPAddress has trailing bytes")
	}
	addr := append([]byte(nil), data...)
	return ROAEntry{
		AFI:       afi,
		Prefix:    Prefix{AFI: afi, SAFI: SAFIUnicast, Bits: bits, Addr: addr},
		MaxLength: maxLen,
	}, nil
}

// EncodeROA builds a strict DER RouteOriginAttestation for the given origin AS
// and triples. It groups entries by AFI into IPAddressFamily blocks.
func EncodeROA(originASN uint32, entries []ROAEntry) []byte {
	var families []byte
	for _, afi := range []uint16{AFIIPv4, AFIIPv6} {
		var addrs []byte
		for _, e := range entries {
			if e.AFI != afi {
				continue
			}
			addr := e.Prefix.addrBytes()
			bits := e.Prefix.Bits
			rem := bits % 8
			unused := (8 - rem) % 8
			if rem != 0 {
				addr = append([]byte(nil), addr...)
				addr[len(addr)-1] &= byte(0xFF << (8 - rem)) // clear unused low bits
			}
			ipAddr := derEncodeTLV(derTagSequence, concatBytes(
				derEncodeBitString(addr, unused),
				derEncodeInteger(uint32(e.MaxLength))))
			addrs = append(addrs, ipAddr...)
		}
		if len(addrs) == 0 {
			continue
		}
		var afiBytes [2]byte
		binary.BigEndian.PutUint16(afiBytes[:], afi)
		family := derEncodeTLV(derTagSequence, concatBytes(
			derEncodeOctetString(afiBytes[:]),
			derEncodeTLV(derTagSequence, addrs)))
		families = append(families, family...)
	}
	version := derEncodeTLV(derTagContext0Constructed, derEncodeInteger(0))
	body := concatBytes(version, derEncodeInteger(originASN), derEncodeTLV(derTagSequence, families))
	return derEncodeTLV(derTagSequence, body)
}

// concatBytes concatenates byte slices.
func concatBytes(parts ...[]byte) []byte {
	n := 0
	for _, p := range parts {
		n += len(p)
	}
	out := make([]byte, 0, n)
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}
