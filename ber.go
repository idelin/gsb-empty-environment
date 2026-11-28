// Package ldapguard implements a defensive LDAPv3 (RFC 4511) wire-format
// parser and security policy engine for directory proxy gateways. It parses
// raw BER-encoded LDAPMessage envelopes, BindRequest and SearchRequest
// protocol operations, recursive search filters, and RFC 4514 distinguished
// names, rejecting malformed encodings and authentication/authorization
// bypass attempts. It depends only on the Go standard library.
package ldapguard

import (
	"errors"
	"fmt"
)

// BER element classes.
const (
	ClassUniversal   byte = 0
	ClassApplication byte = 1
	ClassContext     byte = 2
	ClassPrivate     byte = 3
)

// Universal tags used by LDAP.
const (
	tagBoolean     = 1
	tagInteger     = 2
	tagOctetString = 4
	tagEnumerated  = 10
	tagSequence    = 16
)

var (
	// ErrTruncated indicates a BER element whose header or content runs
	// past the end of the available input.
	ErrTruncated = errors.New("ldapguard: truncated BER element")
	// ErrIndefiniteLength indicates use of BER indefinite-length form,
	// which LDAP (RFC 4511 5.1) forbids.
	ErrIndefiniteLength = errors.New("ldapguard: indefinite-length BER encoding rejected")
	// ErrNonMinimalLength indicates a length encoded in long form when
	// short form was required, or with superfluous leading zero octets.
	ErrNonMinimalLength = errors.New("ldapguard: non-minimal BER length encoding")
	// ErrLengthOverflow indicates a length field too large to represent.
	ErrLengthOverflow = errors.New("ldapguard: BER length field too large")
	// ErrTagOverflow indicates a high-tag-number form that overflows.
	ErrTagOverflow = errors.New("ldapguard: BER tag number too large")
	// ErrNonMinimalInteger indicates an INTEGER with redundant sign octets.
	ErrNonMinimalInteger = errors.New("ldapguard: non-minimal BER integer encoding")
	// ErrDepthLimit indicates nesting deeper than Limits.MaxDepth.
	ErrDepthLimit = errors.New("ldapguard: BER nesting depth limit exceeded")
	// ErrTrailingBytes indicates unconsumed bytes after the LDAPMessage.
	ErrTrailingBytes = errors.New("ldapguard: trailing unconsumed bytes after LDAPMessage")
	// ErrMessageTooLarge indicates input exceeding Limits.MaxMessageSize.
	ErrMessageTooLarge = errors.New("ldapguard: message exceeds maximum size")
	// ErrMalformed indicates a structurally invalid LDAP element.
	ErrMalformed = errors.New("ldapguard: malformed LDAP element")
)

// Limits bounds the resources a single message may consume.
type Limits struct {
	// MaxMessageSize is the maximum accepted LDAPMessage size in bytes.
	MaxMessageSize int
	// MaxDepth is the maximum BER nesting depth (anti stack-exhaustion).
	MaxDepth int
	// MaxFilterDepth is the maximum search filter nesting depth.
	MaxFilterDepth int
	// MaxFilterNodes is the maximum total number of filter nodes.
	MaxFilterNodes int
}

// DefaultLimits returns conservative defaults suitable for a gateway.
func DefaultLimits() Limits {
	return Limits{
		MaxMessageSize: 1 << 20,
		MaxDepth:       32,
		MaxFilterDepth: 16,
		MaxFilterNodes: 1000,
	}
}

func (l Limits) withDefaults() Limits {
	d := DefaultLimits()
	if l.MaxMessageSize <= 0 {
		l.MaxMessageSize = d.MaxMessageSize
	}
	if l.MaxDepth <= 0 {
		l.MaxDepth = d.MaxDepth
	}
	if l.MaxFilterDepth <= 0 {
		l.MaxFilterDepth = d.MaxFilterDepth
	}
	if l.MaxFilterNodes <= 0 {
		l.MaxFilterNodes = d.MaxFilterNodes
	}
	return l
}

// TLV is a decoded BER type-length-value element. Value holds the content
// octets only (no identifier or length octets).
type TLV struct {
	Class       byte
	Tag         int
	Constructed bool
	Value       []byte
}

// readTLV decodes exactly one BER element from the front of b and returns
// it along with the unconsumed remainder.
func readTLV(b []byte) (TLV, []byte, error) {
	var t TLV
	if len(b) < 2 {
		return t, nil, ErrTruncated
	}
	id := b[0]
	t.Class = id >> 6
	t.Constructed = id&0x20 != 0
	tag := int(id & 0x1f)
	i := 1
	if tag == 0x1f {
		// High-tag-number form (base-128 continuation octets).
		tag = 0
		for {
			if i >= len(b) {
				return t, nil, ErrTruncated
			}
			c := b[i]
			i++
			if tag > 1<<24 {
				return t, nil, ErrTagOverflow
			}
			tag = tag<<7 | int(c&0x7f)
			if c&0x80 == 0 {
				break
			}
		}
	}
	t.Tag = tag
	if i >= len(b) {
		return t, nil, ErrTruncated
	}
	lb := b[i]
	i++
	var length int
	switch {
	case lb == 0x80:
		return t, nil, ErrIndefiniteLength
	case lb&0x80 == 0:
		length = int(lb)
	default:
		n := int(lb & 0x7f)
		if n > 4 {
			return t, nil, ErrLengthOverflow
		}
		if i+n > len(b) {
			return t, nil, ErrTruncated
		}
		if b[i] == 0x00 {
			return t, nil, ErrNonMinimalLength
		}
		for j := 0; j < n; j++ {
			length = length<<8 | int(b[i+j])
		}
		i += n
		if length < 0x80 {
			return t, nil, ErrNonMinimalLength
		}
	}
	if length > len(b)-i {
		return t, nil, ErrTruncated
	}
	t.Value = b[i : i+length]
	return t, b[i+length:], nil
}

// expect verifies the element's class and tag.
func (t TLV) expect(class byte, tag int, what string) error {
	if t.Class != class || t.Tag != tag {
		return fmt.Errorf("%w: expected %s (class %d tag %d), got class %d tag %d",
			ErrMalformed, what, class, tag, t.Class, t.Tag)
	}
	return nil
}

// decodeInteger decodes a minimally-encoded signed INTEGER content.
func decodeInteger(v []byte) (int64, error) {
	if len(v) == 0 {
		return 0, fmt.Errorf("%w: empty INTEGER", ErrMalformed)
	}
	if len(v) > 8 {
		return 0, fmt.Errorf("%w: INTEGER too large", ErrLengthOverflow)
	}
	if len(v) > 1 {
		if v[0] == 0x00 && v[1]&0x80 == 0 {
			return 0, ErrNonMinimalInteger
		}
		if v[0] == 0xff && v[1]&0x80 != 0 {
			return 0, ErrNonMinimalInteger
		}
	}
	var n int64
	for _, c := range v {
		n = n<<8 | int64(c)
	}
	if v[0]&0x80 != 0 {
		n -= 1 << uint(len(v)*8)
	}
	return n, nil
}

// decodeBoolean decodes a BOOLEAN content (exactly one content octet).
func decodeBoolean(v []byte) (bool, error) {
	if len(v) != 1 {
		return false, fmt.Errorf("%w: BOOLEAN must have exactly one content octet", ErrMalformed)
	}
	return v[0] != 0, nil
}

// readChild reads the next TLV from *body, advancing it, and enforces the
// nesting depth limit.
func readChild(body *[]byte, depth int, lim *Limits) (TLV, error) {
	if depth > lim.MaxDepth {
		return TLV{}, ErrDepthLimit
	}
	t, rest, err := readTLV(*body)
	if err != nil {
		return TLV{}, err
	}
	*body = rest
	return t, nil
}
