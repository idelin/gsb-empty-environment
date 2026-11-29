// Package rpki implements strict, zero-dependency verification of RPKI
// signed objects (RFC 6488 / RFC 5652 CMS SignedData) and RPKI manifests
// (RFC 9286), including an anti-rollback state machine keyed by the
// issuer key identifier (AKI) of the embedded end-entity certificate.
//
// Only the Go standard library is used. All ASN.1 input is decoded with a
// strict DER (ITU-T X.690) decoder that rejects BER leftovers such as
// indefinite lengths, non-canonical length encodings, mis-ordered SET OF
// members and trailing bytes after the outer encoding.
package rpki

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"math/big"
	"strings"
	"time"
)

// ErrDER is the root sentinel for every strict DER/X.690 rejection.
var ErrDER = errors.New("rpki: strict DER encoding violation")

type tagClass byte

const (
	classUniversal   tagClass = 0
	classApplication tagClass = 1
	classContext     tagClass = 2
	classPrivate     tagClass = 3
)

// tlv is one decoded DER tag-length-value element.
type tlv struct {
	class       tagClass
	tag         int
	constructed bool
	value       []byte
	raw         []byte
}

// parseOneTLV decodes a single DER TLV and returns the element together with
// the unconsumed remainder. It enforces canonical identifier and length
// octets according to ITU-T X.690 section 10.
func parseOneTLV(b []byte) (node *tlv, rest []byte, err error) {
	if len(b) == 0 {
		return nil, nil, io.ErrUnexpectedEOF
	}
	identifier := b[0]
	if identifier&0x1f == 0x1f {
		return nil, nil, fmt.Errorf("%w: multi-byte (high-tag-number) identifiers are not allowed", ErrDER)
	}
	if len(b) < 2 {
		return nil, nil, fmt.Errorf("%w: truncated length octets", ErrDER)
	}

	lengthOctet := b[1]
	var contentLen, headerLen int
	switch {
	case lengthOctet < 0x80:
		contentLen = int(lengthOctet)
		headerLen = 2
	case lengthOctet == 0x80:
		return nil, nil, fmt.Errorf("%w: indefinite length encoding is forbidden", ErrDER)
	case lengthOctet == 0xff:
		return nil, nil, fmt.Errorf("%w: reserved length octet 0xff", ErrDER)
	default:
		numOctets := int(lengthOctet & 0x7f)
		if len(b) < 2+numOctets {
			return nil, nil, fmt.Errorf("%w: truncated long-form length", ErrDER)
		}
		// X.690 10.1: the first content octet of a long-form length must
		// not be zero, otherwise the encoding is non-canonical.
		if b[2] == 0x00 {
			return nil, nil, fmt.Errorf("%w: non-canonical long-form length (leading zero)", ErrDER)
		}
		for i := 0; i < numOctets; i++ {
			contentLen = contentLen<<8 | int(b[2+i])
			if contentLen > len(b) {
				return nil, nil, fmt.Errorf("%w: length exceeds input size", ErrDER)
			}
		}
		// Values below 128 must use the short form.
		if numOctets == 1 && contentLen < 0x80 {
			return nil, nil, fmt.Errorf("%w: non-canonical length (short form required)", ErrDER)
		}
		headerLen = 2 + numOctets
	}

	if len(b) < headerLen+contentLen {
		return nil, nil, fmt.Errorf("%w: truncated value octets", ErrDER)
	}

	node = &tlv{
		class:       tagClass(identifier >> 6),
		tag:         int(identifier & 0x1f),
		constructed: identifier&0x20 != 0,
		value:       b[headerLen : headerLen+contentLen],
		raw:         b[:headerLen+contentLen],
	}
	return node, b[headerLen+contentLen:], nil
}

// parseTLV decodes exactly one outer TLV and rejects any trailing bytes.
func parseTLV(b []byte) (*tlv, error) {
	node, rest, err := parseOneTLV(b)
	if err != nil {
		return nil, err
	}
	if len(rest) != 0 {
		return nil, fmt.Errorf("%w: %d trailing byte(s) after outer encoding", ErrDER, len(rest))
	}
	return node, nil
}

// parseChildren decodes every sibling TLV inside a constructed value and
// requires full consumption.
func parseChildren(value []byte) ([]*tlv, error) {
	var nodes []*tlv
	for len(value) > 0 {
		node, rest, err := parseOneTLV(value)
		if err != nil {
			return nil, err
		}
		nodes = append(nodes, node)
		value = rest
	}
	return nodes, nil
}

// parseSetOf decodes a SET OF value and enforces the DER ordering rule
// (X.690 11.6): member encodings must appear in ascending lexicographic
// order of their full DER encodings.
func parseSetOf(value []byte) ([]*tlv, error) {
	nodes, err := parseChildren(value)
	if err != nil {
		return nil, err
	}
	for i := 1; i < len(nodes); i++ {
		if bytes.Compare(nodes[i-1].raw, nodes[i].raw) > 0 {
			return nil, fmt.Errorf("%w: SET OF members are not in ascending DER order", ErrDER)
		}
	}
	return nodes, nil
}

func (n *tlv) isUniversal(tag int, constructed bool) bool {
	return n.class == classUniversal && n.tag == tag && n.constructed == constructed
}

func (n *tlv) isContext(tag int, constructed bool) bool {
	return n.class == classContext && n.tag == tag && n.constructed == constructed
}

func expectUniversal(n *tlv, tag int, constructed bool) error {
	if !n.isUniversal(tag, constructed) {
		return fmt.Errorf("%w: expected universal tag %d (constructed=%v), got class=%d tag=%d constructed=%v",
			ErrDER, tag, constructed, n.class, n.tag, n.constructed)
	}
	return nil
}

func expectContext(n *tlv, tag int, constructed bool) error {
	if !n.isContext(tag, constructed) {
		return fmt.Errorf("%w: expected context tag [%d] (constructed=%v), got class=%d tag=%d constructed=%v",
			ErrDER, tag, constructed, n.class, n.tag, n.constructed)
	}
	return nil
}

// parseDERInteger decodes a DER INTEGER with minimal-content checks.
func parseDERInteger(v []byte) (*big.Int, error) {
	if len(v) == 0 {
		return nil, fmt.Errorf("%w: INTEGER with empty content", ErrDER)
	}
	if len(v) > 1 {
		if v[0] == 0x00 && v[1]&0x80 == 0 {
			return nil, fmt.Errorf("%w: non-minimal INTEGER (superfluous leading 0x00)", ErrDER)
		}
		if v[0] == 0xff && v[1]&0x80 != 0 {
			return nil, fmt.Errorf("%w: non-minimal INTEGER (superfluous leading 0xff)", ErrDER)
		}
	}
	n := new(big.Int).SetBytes(v)
	// DER INTEGER is a two's-complement signed value: a high bit set on
	// the first content octet means the value is negative.
	if v[0]&0x80 != 0 {
		shift := new(big.Int).Lsh(big.NewInt(1), uint(len(v)*8))
		n.Sub(n, shift)
	}
	return n, nil
}

// parseNonNegativeInteger rejects negative and non-minimal INTEGER values.
func parseNonNegativeInteger(v []byte) (*big.Int, error) {
	if len(v) == 0 {
		return nil, fmt.Errorf("%w: INTEGER with empty content", ErrDER)
	}
	n, err := parseDERInteger(v)
	if err != nil {
		return nil, err
	}
	if n.Sign() < 0 {
		return nil, fmt.Errorf("%w: negative INTEGER is not allowed here", ErrDER)
	}
	return n, nil
}

// checkOID performs basic structural validation of an OBJECT IDENTIFIER
// value, including minimal base-128 sub-identifier encoding.
func checkOID(value []byte) error {
	if len(value) == 0 {
		return fmt.Errorf("%w: empty OBJECT IDENTIFIER", ErrDER)
	}
	i := 1
	for i < len(value) {
		// A sub-identifier starting with 0x80 is non-minimal.
		if value[i] == 0x80 {
			return fmt.Errorf("%w: non-minimal OID sub-identifier", ErrDER)
		}
		for {
			if i >= len(value) {
				return fmt.Errorf("%w: truncated OID sub-identifier", ErrDER)
			}
			octet := value[i]
			i++
			if octet&0x80 == 0 {
				break
			}
		}
	}
	return nil
}

func oidEquals(node *tlv, wantValue []byte) bool {
	return node.isUniversal(0x06, false) && bytes.Equal(node.value, wantValue)
}

// parseBitString decodes a primitive BIT STRING.
func parseBitString(n *tlv) (unusedBits int, data []byte, err error) {
	if err = expectUniversal(n, 0x03, false); err != nil {
		return 0, nil, err
	}
	if len(n.value) == 0 {
		return 0, nil, fmt.Errorf("%w: BIT STRING with empty content", ErrDER)
	}
	unusedBits = int(n.value[0])
	if unusedBits < 0 || unusedBits > 7 {
		return 0, nil, fmt.Errorf("%w: BIT STRING unused-bits octet out of range", ErrDER)
	}
	return unusedBits, n.value[1:], nil
}

// parseGeneralizedTime decodes an RPKI GeneralizedTime: GMT (Z), seconds
// present, no fractional seconds, layout yyyyMMddHHmmssZ.
func parseGeneralizedTime(n *tlv) (time.Time, error) {
	if err := expectUniversal(n, 0x18, false); err != nil {
		return time.Time{}, err
	}
	s := string(n.value)
	if !strings.HasSuffix(s, "Z") {
		return time.Time{}, fmt.Errorf("%w: GeneralizedTime must use GMT (Z) suffix", ErrDER)
	}
	if strings.ContainsAny(s, ".,") {
		return time.Time{}, fmt.Errorf("%w: fractional seconds are forbidden in GeneralizedTime", ErrDER)
	}
	t, err := time.Parse("20060102150405Z", s)
	if err != nil {
		return time.Time{}, fmt.Errorf("%w: invalid GeneralizedTime %q: %v", ErrDER, s, err)
	}
	return t, nil
}

// parseUTCTime decodes a CMS UTCTime attribute value (GMT, with seconds).
func parseUTCTime(n *tlv) (time.Time, error) {
	if err := expectUniversal(n, 0x17, false); err != nil {
		return time.Time{}, err
	}
	s := string(n.value)
	if !strings.HasSuffix(s, "Z") {
		return time.Time{}, fmt.Errorf("%w: UTCTime must use GMT (Z) suffix", ErrDER)
	}
	t, err := time.Parse("060102150405Z", s)
	if err != nil {
		return time.Time{}, fmt.Errorf("%w: invalid UTCTime %q: %v", ErrDER, s, err)
	}
	return t, nil
}

// parseIA5String decodes an IA5String and verifies every byte is ASCII.
func parseIA5String(n *tlv) (string, error) {
	if err := expectUniversal(n, 0x16, false); err != nil {
		return "", err
	}
	for _, c := range n.value {
		if c > 0x7f {
			return "", fmt.Errorf("%w: IA5String contains non-ASCII byte 0x%02x", ErrDER, c)
		}
	}
	return string(n.value), nil
}
