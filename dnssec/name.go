package dnssec

import (
	"bytes"
	"strings"
)

const MaxNameWireLength = 255

// SplitNameWire splits an uncompressed DNS wire name into its labels.
// The terminating root label is omitted. The returned slices alias wire.
func SplitNameWire(wire []byte) ([][]byte, error) {
	labels := make([][]byte, 0, 16)
	for pos := 0; pos < len(wire); {
		length := int(wire[pos])
		pos++
		if length == 0 {
			if pos != len(wire) {
				return nil, wrapNameError("trailing bytes after root label")
			}
			return labels, nil
		}
		if length&0xc0 != 0 {
			return nil, wrapNameError("compression pointer in expanded name")
		}
		if pos+length > len(wire) {
			return nil, ErrTruncated
		}
		labels = append(labels, wire[pos:pos+length])
		pos += length
	}
	return nil, ErrTruncated
}

// LabelCount returns the number of non-root labels in an uncompressed wire name.
func LabelCount(wire []byte) int {
	count, err := SplitNameWire(wire)
	if err != nil {
		return 0
	}
	return len(count)
}

// CanonicalNameWire returns a lowercase, uncompressed copy of an expanded name.
// DNS name comparison and DNSSEC canonical wire forms use ASCII lower-case labels.
func CanonicalNameWire(wire []byte) []byte {
	out := append([]byte(nil), wire...)
	for pos := 0; pos < len(out); {
		length := int(out[pos])
		pos++
		if length == 0 {
			break
		}
		if length&0xc0 != 0 {
			break
		}
		for end := pos + length; pos < end; pos++ {
			if out[pos] >= 'A' && out[pos] <= 'Z' {
				out[pos] += 'a' - 'A'
			}
		}
	}
	return out
}

// EqualCanonicalName compares two names using canonical DNS label comparison.
func EqualCanonicalName(a, b []byte) bool {
	return bytes.Equal(CanonicalNameWire(a), CanonicalNameWire(b))
}

// NameToPresentation renders an uncompressed wire name as a dotted presentation name.
func NameToPresentation(wire []byte) string {
	labels, err := SplitNameWire(wire)
	if err != nil || len(labels) == 0 {
		return "."
	}
	var builder strings.Builder
	for labelIndex, label := range labels {
		if labelIndex > 0 {
			builder.WriteByte('.')
		}
		for _, octet := range label {
			switch {
			case octet == '.', octet == '\\':
				builder.WriteByte('\\')
				builder.WriteByte(byte(octet))
			case octet < 0x20 || octet > 0x7e:
				builder.WriteByte('\\')
				builder.WriteByte(byte('0' + (octet/100)%10))
				builder.WriteByte(byte('0' + (octet/10)%10))
				builder.WriteByte(byte('0' + octet%10))
			default:
				builder.WriteByte(byte(octet))
			}
		}
	}
	builder.WriteByte('.')
	return builder.String()
}

// EncodeName encodes a dotted presentation name into lower-case uncompressed wire form.
// It accepts ordinary labels and the common DNS escapes (\., \\, and \DDD).
func EncodeName(name string) ([]byte, error) {
	if name == "." || name == "" {
		return []byte{0}, nil
	}
	if strings.HasSuffix(name, ".") {
		name = name[:len(name)-1]
	}

	var wire []byte
	var label []byte
	flush := func() error {
		if len(label) == 0 {
			return wrapNameError("empty label")
		}
		if len(label) > 63 {
			return ErrInvalidName
		}
		wire = append(wire, byte(len(label)))
		wire = append(wire, label...)
		label = label[:0]
		return nil
	}

	for index := 0; index < len(name); index++ {
		ch := name[index]
		if ch == '.' {
			if err := flush(); err != nil {
				return nil, err
			}
			continue
		}
		if ch == '\\' && index+1 < len(name) {
			index++
			escaped := name[index]
			if escaped >= '0' && escaped <= '9' && index+2 < len(name) {
				digits := name[index : index+3]
				value := int(digits[0]-'0')*100 + int(digits[1]-'0')*10 + int(digits[2]-'0')
				if value > 255 {
					return nil, ErrInvalidName
				}
				label = append(label, byte(value))
				index += 2
				continue
			}
			label = append(label, escaped)
			continue
		}
		if ch >= 'A' && ch <= 'Z' {
			ch += 'a' - 'A'
		}
		label = append(label, ch)
	}
	if err := flush(); err != nil {
		return nil, err
	}
	wire = append(wire, 0)
	if len(wire) > MaxNameWireLength {
		return nil, ErrNameTooLong
	}
	return wire, nil
}

// PrependLabel returns wire with label prepended to an existing absolute wire name.
func PrependLabel(label []byte, name []byte) ([]byte, error) {
	if len(label) == 0 || len(label) > 63 {
		return nil, ErrInvalidName
	}
	if len(name) == 0 || name[len(name)-1] != 0 {
		return nil, ErrInvalidName
	}
	out := make([]byte, 0, 1+len(label)+len(name))
	out = append(out, byte(len(label)))
	out = append(out, label...)
	out = append(out, name...)
	if len(out) > MaxNameWireLength {
		return nil, ErrNameTooLong
	}
	return out, nil
}

// ParentNameWire returns the absolute name after removing its leftmost label.
func ParentNameWire(wire []byte) ([]byte, error) {
	labels, err := SplitNameWire(wire)
	if err != nil {
		return nil, err
	}
	if len(labels) == 0 {
		return nil, ErrInvalidName
	}
	if len(labels) == 1 {
		return []byte{0}, nil
	}
	var out []byte
	for _, label := range labels[1:] {
		out = append(out, byte(len(label)))
		out = append(out, label...)
	}
	out = append(out, 0)
	return out, nil
}

// NameInZone reports whether name is equal to zone or a strict/full-label subdomain.
// Inputs should be canonical uncompressed wire names.
func NameInZone(name, zone []byte) bool {
	nameLabels, err := SplitNameWire(name)
	if err != nil {
		return false
	}
	zoneLabels, err := SplitNameWire(zone)
	if err != nil {
		return false
	}
	if len(nameLabels) < len(zoneLabels) {
		return false
	}
	offset := len(nameLabels) - len(zoneLabels)
	for index, zoneLabel := range zoneLabels {
		if !equalLabelFold(nameLabels[offset+index], zoneLabel) {
			return false
		}
	}
	return true
}

// WildcardMatchesQuery implements the label-aware DNS wildcard match used after
// RRSIG Labels reconstruction. A wildcard's literal "*" label replaces exactly
// one query label.
func WildcardMatchesQuery(wildcardOwner, qname []byte) bool {
	wildcardLabels, err := SplitNameWire(CanonicalNameWire(wildcardOwner))
	if err != nil || len(wildcardLabels) == 0 {
		return false
	}
	if len(wildcardLabels[0]) != 1 || wildcardLabels[0][0] != '*' {
		return false
	}
	queryLabels, err := SplitNameWire(CanonicalNameWire(qname))
	if err != nil || len(queryLabels) != len(wildcardLabels) {
		return false
	}
	for index := 1; index < len(wildcardLabels); index++ {
		if !equalLabelFold(queryLabels[index], wildcardLabels[index]) {
			return false
		}
	}
	return true
}

func equalLabelFold(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for index := range a {
		av := a[index]
		bv := b[index]
		if av >= 'A' && av <= 'Z' {
			av += 'a' - 'A'
		}
		if bv >= 'A' && bv <= 'Z' {
			bv += 'a' - 'A'
		}
		if av != bv {
			return false
		}
	}
	return true
}

func wrapNameError(message string) error {
	return &NameError{Message: message}
}

// NameError describes an invalid domain name encoding.
type NameError struct{ Message string }

func (e *NameError) Error() string { return "dnssec: " + e.Message }

func (e *NameError) Unwrap() error { return ErrInvalidName }
