package ldapguard

import (
	"encoding/hex"
	"errors"
	"fmt"
	"sort"
	"strings"
)

// ErrInvalidDN indicates a distinguished name that violates RFC 4514.
var ErrInvalidDN = errors.New("ldapguard: invalid distinguished name")

// AttributeTypeAndValue is one component of an RDN.
type AttributeTypeAndValue struct {
	Type  string // attribute type as written (descr or numericoid)
	Value string // decoded value (hex escapes and special escapes resolved)
	// Binary is true when the value used the RFC 4514 #hex form; Raw then
	// holds the decoded octets and Value holds them as a string.
	Binary bool
	Raw    []byte
}

// RDN is a relative distinguished name: a set of one or more AVAs.
type RDN struct {
	AVAs []AttributeTypeAndValue
}

// DN is a parsed distinguished name. RDNs are ordered leaf-first, exactly
// as they appear left-to-right in the string form. A DN with zero RDNs is
// the root DSE (empty DN).
type DN struct {
	RDNs []RDN
}

// wellKnownOIDs maps numeric attribute OIDs to their short descr form so
// that "2.5.4.3" and "cn" canonicalize identically.
var wellKnownOIDs = map[string]string{
	"2.5.4.3":                    "cn",
	"2.5.4.4":                    "sn",
	"2.5.4.5":                    "serialnumber",
	"2.5.4.6":                    "c",
	"2.5.4.7":                    "l",
	"2.5.4.8":                    "st",
	"2.5.4.9":                    "street",
	"2.5.4.10":                   "o",
	"2.5.4.11":                   "ou",
	"2.5.4.12":                   "title",
	"2.5.4.42":                   "givenname",
	"2.5.4.43":                   "initials",
	"2.5.4.46":                   "dnqualifier",
	"0.9.2342.19200300.100.1.1":  "uid",
	"0.9.2342.19200300.100.1.25": "dc",
	"1.2.840.113549.1.9.1":       "emailaddress",
}

// ParseDN parses an RFC 4514 string representation of a distinguished name.
func ParseDN(s string) (*DN, error) {
	p := &dnParser{s: s}
	dn := &DN{}
	p.skipSpaces()
	if p.eof() {
		return dn, nil
	}
	for {
		rdn, err := p.parseRDN()
		if err != nil {
			return nil, err
		}
		dn.RDNs = append(dn.RDNs, rdn)
		p.skipSpaces()
		if p.eof() {
			break
		}
		if p.s[p.pos] != ',' {
			return nil, fmt.Errorf("%w: expected ',' at offset %d", ErrInvalidDN, p.pos)
		}
		p.pos++
		p.skipSpaces()
		if p.eof() {
			return nil, fmt.Errorf("%w: trailing ',' at end of DN", ErrInvalidDN)
		}
	}
	return dn, nil
}

// NormalizeDN parses s and returns its canonical comparison form.
func NormalizeDN(s string) (string, error) {
	dn, err := ParseDN(s)
	if err != nil {
		return "", err
	}
	return dn.Canonical(), nil
}

// Canonical returns a normalized string suitable for ACL comparison:
// attribute types are lowercased (well-known OIDs mapped to their descr),
// hex and special escapes are decoded, insignificant whitespace is removed,
// values are case-folded, and multi-valued RDN components are sorted.
func (d *DN) Canonical() string {
	parts := make([]string, len(d.RDNs))
	for i, rdn := range d.RDNs {
		parts[i] = canonicalRDN(rdn)
	}
	return strings.Join(parts, ",")
}

func canonicalRDN(rdn RDN) string {
	avas := make([]string, len(rdn.AVAs))
	for j, ava := range rdn.AVAs {
		avas[j] = ava.canonical()
	}
	sort.Strings(avas)
	return strings.Join(avas, "+")
}

func (a AttributeTypeAndValue) canonical() string {
	t := normalizeAttrType(a.Type)
	if a.Binary {
		return t + "=#" + hex.EncodeToString(a.Raw)
	}
	return t + "=" + strings.ToLower(a.Value)
}

func normalizeAttrType(t string) string {
	l := strings.ToLower(t)
	if descr, ok := wellKnownOIDs[l]; ok {
		return descr
	}
	return l
}

// Equal reports whether two DNs have the same canonical form.
func (d *DN) Equal(other *DN) bool {
	return d.Canonical() == other.Canonical()
}

// IsWithin reports whether d lies inside the subtree rooted at base,
// i.e. base's RDNs form the trailing (rightmost) portion of d's RDNs.
// The empty base DN (root DSE) contains every DN.
func (d *DN) IsWithin(base *DN) bool {
	if len(base.RDNs) > len(d.RDNs) {
		return false
	}
	off := len(d.RDNs) - len(base.RDNs)
	for i := 0; i < len(base.RDNs); i++ {
		if canonicalRDN(d.RDNs[off+i]) != canonicalRDN(base.RDNs[i]) {
			return false
		}
	}
	return true
}

type dnParser struct {
	s   string
	pos int
}

func (p *dnParser) eof() bool { return p.pos >= len(p.s) }

func (p *dnParser) skipSpaces() {
	for !p.eof() && p.s[p.pos] == ' ' {
		p.pos++
	}
}

func (p *dnParser) parseRDN() (RDN, error) {
	var rdn RDN
	for {
		ava, err := p.parseAVA()
		if err != nil {
			return rdn, err
		}
		rdn.AVAs = append(rdn.AVAs, ava)
		p.skipSpaces()
		if p.eof() || p.s[p.pos] != '+' {
			break
		}
		p.pos++
		p.skipSpaces()
		if p.eof() {
			return rdn, fmt.Errorf("%w: trailing '+' in multi-valued RDN", ErrInvalidDN)
		}
	}
	return rdn, nil
}

func (p *dnParser) parseAVA() (AttributeTypeAndValue, error) {
	var ava AttributeTypeAndValue
	typ, err := p.parseAttributeType()
	if err != nil {
		return ava, err
	}
	ava.Type = typ
	p.skipSpaces()
	if p.eof() || p.s[p.pos] != '=' {
		return ava, fmt.Errorf("%w: expected '=' after attribute type at offset %d", ErrInvalidDN, p.pos)
	}
	p.pos++
	p.skipSpaces()
	if p.eof() {
		return ava, nil // empty value is permitted
	}
	switch p.s[p.pos] {
	case '#':
		p.pos++
		start := p.pos
		for !p.eof() && isHexDigit(p.s[p.pos]) {
			p.pos++
		}
		if p.pos == start || (p.pos-start)%2 != 0 {
			return ava, fmt.Errorf("%w: malformed #hex value at offset %d", ErrInvalidDN, start)
		}
		raw, err := hex.DecodeString(p.s[start:p.pos])
		if err != nil {
			return ava, fmt.Errorf("%w: %v", ErrInvalidDN, err)
		}
		ava.Binary = true
		ava.Raw = raw
		ava.Value = string(raw)
	case '"':
		v, err := p.parseQuotedValue()
		if err != nil {
			return ava, err
		}
		ava.Value = v
	default:
		v, err := p.parseBareValue()
		if err != nil {
			return ava, err
		}
		ava.Value = v
	}
	return ava, nil
}

func (p *dnParser) parseAttributeType() (string, error) {
	if p.eof() {
		return "", fmt.Errorf("%w: missing attribute type", ErrInvalidDN)
	}
	start := p.pos
	c := p.s[p.pos]
	switch {
	case isAlpha(c):
		for !p.eof() {
			c = p.s[p.pos]
			if !isAlpha(c) && !isDigit(c) && c != '-' {
				break
			}
			p.pos++
		}
	case isDigit(c):
		for !p.eof() {
			c = p.s[p.pos]
			if !isDigit(c) && c != '.' {
				break
			}
			p.pos++
		}
		if !isNumericOID(p.s[start:p.pos]) {
			return "", fmt.Errorf("%w: malformed numericoid %q", ErrInvalidDN, p.s[start:p.pos])
		}
	default:
		return "", fmt.Errorf("%w: invalid attribute type at offset %d", ErrInvalidDN, p.pos)
	}
	return p.s[start:p.pos], nil
}

// parseQuotedValue parses a double-quoted attribute value. Spaces inside
// the quotes are significant and preserved.
func (p *dnParser) parseQuotedValue() (string, error) {
	p.pos++ // consume opening quote
	var buf []byte
	for !p.eof() {
		c := p.s[p.pos]
		switch c {
		case '"':
			p.pos++
			return string(buf), nil
		case '\\':
			p.pos++
			b, err := p.parseEscape()
			if err != nil {
				return "", err
			}
			buf = append(buf, b)
		default:
			buf = append(buf, c)
			p.pos++
		}
	}
	return "", fmt.Errorf("%w: unterminated quoted value", ErrInvalidDN)
}

// parseBareValue parses an unquoted attribute value up to an unescaped
// ',', '+' or end of input. Trailing unescaped spaces are insignificant
// and trimmed; escaped spaces are preserved.
func (p *dnParser) parseBareValue() (string, error) {
	var buf []byte
	trimTo := 0
	for !p.eof() {
		c := p.s[p.pos]
		if c == ',' || c == '+' {
			break
		}
		if c == '\\' {
			p.pos++
			b, err := p.parseEscape()
			if err != nil {
				return "", err
			}
			buf = append(buf, b)
			trimTo = len(buf)
			continue
		}
		buf = append(buf, c)
		if c != ' ' {
			trimTo = len(buf)
		}
		p.pos++
	}
	return string(buf[:trimTo]), nil
}

// parseEscape parses the sequence after a backslash: either two hex
// digits (\XX) or one of the RFC 4514 special characters.
func (p *dnParser) parseEscape() (byte, error) {
	if p.eof() {
		return 0, fmt.Errorf("%w: dangling escape at end of DN", ErrInvalidDN)
	}
	c := p.s[p.pos]
	if isHexDigit(c) {
		if p.pos+1 >= len(p.s) || !isHexDigit(p.s[p.pos+1]) {
			return 0, fmt.Errorf("%w: hex escape requires two hex digits at offset %d", ErrInvalidDN, p.pos-1)
		}
		v := unhex(c)<<4 | unhex(p.s[p.pos+1])
		p.pos += 2
		return v, nil
	}
	switch c {
	case ' ', '"', '#', '+', ',', ';', '<', '=', '>', '\\':
		p.pos++
		return c, nil
	}
	return 0, fmt.Errorf("%w: invalid escape \\%c at offset %d", ErrInvalidDN, c, p.pos-1)
}

func isHexDigit(c byte) bool {
	return isDigit(c) || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F')
}

func unhex(c byte) byte {
	switch {
	case isDigit(c):
		return c - '0'
	case c >= 'a' && c <= 'f':
		return c - 'a' + 10
	default:
		return c - 'A' + 10
	}
}
