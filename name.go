package dnssec

import (
	"bytes"
	"fmt"
	"sort"
	"strings"
)

// Name is a validated DNS domain name.  Labels are stored as raw octets so
// that arbitrary wire-format labels survive a decode/encode round trip.
type Name struct {
	labels [][]byte
}

// ParseName parses RFC 1035 presentation format.  A trailing dot is
// accepted, but the name is stored as an absolute name either way.  The root
// is represented by ".".
func ParseName(s string) (Name, error) {
	if s == "." {
		return Name{}, nil
	}
	if s == "" {
		return Name{}, fmt.Errorf("%w: empty domain name", ErrEmptyLabel)
	}

	var labels [][]byte
	label := make([]byte, 0, 16)
	hadTrailingDot := false

	for i := 0; i < len(s); {
		switch s[i] {
		case '.':
			if len(label) == 0 {
				return Name{}, fmt.Errorf("%w at byte %d", ErrEmptyLabel, i)
			}
			labels = append(labels, append([]byte(nil), label...))
			label = label[:0]
			i++
			hadTrailingDot = i == len(s)
		case '\\':
			i++
			if i >= len(s) {
				return Name{}, ErrInvalidEscape
			}
			if s[i] >= '0' && s[i] <= '9' {
				if i+2 >= len(s) ||
					s[i+1] < '0' || s[i+1] > '9' ||
					s[i+2] < '0' || s[i+2] > '9' {
					return Name{}, fmt.Errorf("%w: decimal escape needs three digits", ErrInvalidEscape)
				}
				v := int(s[i]-'0')*100 + int(s[i+1]-'0')*10 + int(s[i+2]-'0')
				if v > 255 {
					return Name{}, fmt.Errorf("%w: decimal escape out of range", ErrInvalidEscape)
				}
				label = append(label, byte(v))
				i += 3
			} else {
				label = append(label, s[i])
				i++
			}
		default:
			label = append(label, s[i])
			i++
		}
	}

	if len(label) != 0 {
		labels = append(labels, append([]byte(nil), label...))
	} else if !hadTrailingDot && len(labels) == 0 {
		return Name{}, ErrEmptyLabel
	}

	n := Name{labels: labels}
	if err := n.validate(); err != nil {
		return Name{}, err
	}
	return n, nil
}

// NewName creates a name from raw labels.  Labels are not interpreted as
// presentation-form escapes.
func NewName(labels ...string) (Name, error) {
	n := Name{labels: make([][]byte, len(labels))}
	for i, label := range labels {
		n.labels[i] = []byte(label)
	}
	if err := n.validate(); err != nil {
		return Name{}, err
	}
	return n, nil
}

func (n Name) validate() error {
	wireLen := 1 // terminating root octet
	for _, label := range n.labels {
		if len(label) == 0 {
			return ErrEmptyLabel
		}
		if len(label) > 63 {
			return fmt.Errorf("%w: got %d", ErrLabelTooLong, len(label))
		}
		wireLen += 1 + len(label)
	}
	if wireLen > 255 {
		return fmt.Errorf("%w: got %d", ErrNameTooLong, wireLen)
	}
	return nil
}

// Labels returns the labels from left to right.  The root has zero labels.
func (n Name) Labels() []string {
	out := make([]string, len(n.labels))
	for i := range n.labels {
		out[i] = string(n.labels[i])
	}
	return out
}

// IsRoot reports whether n is the DNS root.
func (n Name) IsRoot() bool { return len(n.labels) == 0 }

// NumLabels returns the number of labels, excluding the root label.
func (n Name) NumLabels() int { return len(n.labels) }

// String returns RFC 1035 presentation format without a trailing dot, except
// for the root which is returned as ".".
func (n Name) String() string {
	if n.IsRoot() {
		return "."
	}
	var b strings.Builder
	for i, label := range n.labels {
		if i != 0 {
			b.WriteByte('.')
		}
		appendEscapedLabel(&b, label)
	}
	return b.String()
}

func appendEscapedLabel(b *strings.Builder, label []byte) {
	for _, c := range label {
		switch {
		case c == '.' || c == '\\':
			b.WriteByte('\\')
			b.WriteByte(c)
		case c >= 0x21 && c <= 0x7e:
			b.WriteByte(c)
		default:
			fmt.Fprintf(b, "\\%03d", c)
		}
	}
}

// Wire returns the uncompressed RFC 1035 wire encoding, preserving case.
func (n Name) Wire() ([]byte, error) {
	if err := n.validate(); err != nil {
		return nil, err
	}
	out := make([]byte, 0, nameWireLen(n.labels))
	for _, label := range n.labels {
		out = append(out, byte(len(label)))
		out = append(out, label...)
	}
	out = append(out, 0)
	return out, nil
}

// CanonicalWire returns the lower-case uncompressed wire form used by RFC
// 5155 hashing.
func (n Name) CanonicalWire() ([]byte, error) {
	wire, err := n.Wire()
	if err != nil {
		return nil, err
	}
	for i, c := range wire {
		if c >= 'A' && c <= 'Z' {
			wire[i] = c + ('a' - 'A')
		}
	}
	return wire, nil
}

func nameWireLen(labels [][]byte) int {
	size := 1
	for _, label := range labels {
		size += 1 + len(label)
	}
	return size
}

// Canonical returns a copy with ASCII letters in every label folded to lower
// case.  DNS canonical ordering is case-insensitive.
func (n Name) Canonical() Name {
	out := Name{labels: make([][]byte, len(n.labels))}
	for i, label := range n.labels {
		out.labels[i] = append([]byte(nil), label...)
		for j, c := range out.labels[i] {
			if c >= 'A' && c <= 'Z' {
				out.labels[i][j] = c + ('a' - 'A')
			}
		}
	}
	return out
}

// Parent removes the leftmost label.  The root has no parent.
func (n Name) Parent() (Name, bool) {
	if len(n.labels) == 0 {
		return Name{}, false
	}
	return Name{labels: n.labels[1:]}, true
}

// Suffix removes drop labels from the left.  Suffix(0) is n itself.
func (n Name) Suffix(drop int) (Name, error) {
	if drop < 0 || drop > len(n.labels) {
		return Name{}, fmt.Errorf("dnssec: invalid label drop %d", drop)
	}
	return Name{labels: n.labels[drop:]}, nil
}

// Prepend adds a raw label on the left.
func (n Name) Prepend(label string) (Name, error) {
	if len(label) == 0 {
		return Name{}, ErrEmptyLabel
	}
	if len(label) > 63 {
		return Name{}, fmt.Errorf("%w: got %d", ErrLabelTooLong, len(label))
	}
	labels := make([][]byte, 0, len(n.labels)+1)
	labels = append(labels, []byte(label))
	labels = append(labels, n.labels...)
	out := Name{labels: labels}
	if err := out.validate(); err != nil {
		return Name{}, err
	}
	return out, nil
}

// Equal reports case-insensitive DNS name equality.
func (n Name) Equal(other Name) bool {
	return n.Compare(other) == 0
}

// Compare implements RFC 4034 canonical DNS name ordering: labels are
// compared from the root toward the leaf, case-insensitively, as unsigned
// octet strings.  A name sorts before a more-specific descendant.
func (n Name) Compare(other Name) int {
	i, j := len(n.labels)-1, len(other.labels)-1
	for i >= 0 && j >= 0 {
		if c := bytes.Compare(foldASCII(n.labels[i]), foldASCII(other.labels[j])); c != 0 {
			return c
		}
		i--
		j--
	}
	switch {
	case i < 0 && j < 0:
		return 0
	case i < 0:
		return -1
	default:
		return 1
	}
}

func foldASCII(in []byte) []byte {
	out := make([]byte, len(in))
	copy(out, in)
	for i, c := range out {
		if c >= 'A' && c <= 'Z' {
			out[i] = c + ('a' - 'A')
		}
	}
	return out
}

// EncodeName encodes a presentation-form name without compression.
func EncodeName(name string) ([]byte, error) {
	n, err := ParseName(name)
	if err != nil {
		return nil, err
	}
	return n.Wire()
}

// PackName is an alias for EncodeName.
func PackName(name string) ([]byte, error) { return EncodeName(name) }

// CanonicalWireName parses name and returns its lower-case uncompressed wire
// encoding.
func CanonicalWireName(name string) ([]byte, error) {
	n, err := ParseName(name)
	if err != nil {
		return nil, err
	}
	return n.CanonicalWire()
}

// DecodeName decodes one RFC 1035 name from packet at offset.  It returns the
// name in presentation format and the offset immediately after the encoded
// name (after a pointer's second octet when compression was used).
//
// Compression pointers must point strictly backwards and stay in bounds.
// Forward pointers, self pointers, pointer cycles, overlong expanded names,
// and oversized labels are rejected.
func DecodeName(packet []byte, offset int) (string, int, error) {
	name, next, err := decodeName(packet, offset)
	if err != nil {
		return "", offset, err
	}
	return name.String(), next, nil
}

// DecodeNameAsName is DecodeName with a structured Name result.
func DecodeNameAsName(packet []byte, offset int) (Name, int, error) {
	return decodeName(packet, offset)
}

func decodeName(packet []byte, offset int) (Name, int, error) {
	if offset < 0 || offset >= len(packet) {
		return Name{}, offset, fmt.Errorf("%w: name offset %d", ErrTruncated, offset)
	}

	var labels [][]byte
	expandedLen := 0
	next := -1
	pos := offset
	visited := map[int]struct{}{offset: {}}

	for {
		if pos < 0 || pos >= len(packet) {
			return Name{}, offset, fmt.Errorf("%w: name at %d", ErrTruncated, pos)
		}
		if _, seen := visited[pos]; seen && pos != offset {
			return Name{}, offset, fmt.Errorf("%w: position 0x%x", ErrCompressionLoop, pos)
		}
		visited[pos] = struct{}{}
		length := packet[pos]
		switch length & 0xc0 {
		case 0x00:
			if length == 0 {
				if next < 0 {
					next = pos + 1
				}
				if expandedLen+1 > 255 {
					return Name{}, offset, fmt.Errorf("%w: %d octets", ErrNameTooLong, expandedLen+1)
				}
				n := Name{labels: labels}
				if err := n.validate(); err != nil {
					return Name{}, offset, err
				}
				return n, next, nil
			}
			labelLen := int(length)
			if labelLen > 63 {
				return Name{}, offset, fmt.Errorf("%w: label length %d", ErrLabelTooLong, labelLen)
			}
			if pos+1+labelLen > len(packet) {
				return Name{}, offset, fmt.Errorf("%w: label at %d", ErrTruncated, pos)
			}
			expandedLen += 1 + labelLen
			if expandedLen+1 > 255 {
				return Name{}, offset, fmt.Errorf("%w: expanded length %d", ErrNameTooLong, expandedLen+1)
			}
			labels = append(labels, append([]byte(nil), packet[pos+1:pos+1+labelLen]...))
			pos += 1 + labelLen

		case 0xc0:
			if pos+1 >= len(packet) {
				return Name{}, offset, fmt.Errorf("%w: pointer at %d", ErrTruncated, pos)
			}
			ptr := int(length&0x3f)<<8 | int(packet[pos+1])
			if next < 0 {
				next = pos + 2
			}
			if ptr >= len(packet) {
				return Name{}, offset, fmt.Errorf("%w: pointer 0x%x at %d", ErrPointerOutOfBounds, ptr, pos)
			}
			if _, seen := visited[ptr]; seen {
				return Name{}, offset, fmt.Errorf("%w: target 0x%x at %d", ErrCompressionLoop, ptr, pos)
			}
			if ptr >= pos {
				if pointerPathLoops(packet, ptr, visited) {
					return Name{}, offset, fmt.Errorf("%w: target 0x%x at %d", ErrCompressionLoop, ptr, pos)
				}
				return Name{}, offset, fmt.Errorf("%w: target 0x%x at %d", ErrCompressionForward, ptr, pos)
			}
			pos = ptr

		default:
			return Name{}, offset, fmt.Errorf("%w: 0x%02x at %d", ErrInvalidLabelType, length, pos)
		}
	}
}

// pointerPathLoops looks ahead through an otherwise invalid forward pointer.
// It distinguishes a true pointer cycle from an ordinary forward reference so
// callers can classify the failure precisely.
func pointerPathLoops(packet []byte, start int, visited map[int]struct{}) bool {
	seen := make(map[int]struct{})
	pos := start
	for {
		if pos < 0 || pos >= len(packet) {
			return false
		}
		if _, ok := visited[pos]; ok {
			return true
		}
		if _, ok := seen[pos]; ok {
			return true
		}
		seen[pos] = struct{}{}

		length := packet[pos]
		switch length & 0xc0 {
		case 0x00:
			if length == 0 {
				return false
			}
			pos += 1 + int(length)
		case 0xc0:
			if pos+1 >= len(packet) {
				return false
			}
			pos = int(length&0x3f)<<8 | int(packet[pos+1])
		default:
			return false
		}
	}
}

// CanonicalName lower-cases a presentation-form DNS name.
func CanonicalName(name string) (string, error) {
	n, err := ParseName(name)
	if err != nil {
		return "", err
	}
	return n.Canonical().String(), nil
}

// CompareCanonicalNames compares two presentation-form names using RFC 4034
// canonical ordering.
func CompareCanonicalNames(a, b string) (int, error) {
	na, err := ParseName(a)
	if err != nil {
		return 0, err
	}
	nb, err := ParseName(b)
	if err != nil {
		return 0, err
	}
	return na.Compare(nb), nil
}

// CanonicalNames returns lower-cased names in canonical DNS order.
func CanonicalNames(names []string) ([]string, error) {
	type item struct {
		text string
		name Name
	}
	items := make([]item, len(names))
	for i, text := range names {
		n, err := ParseName(text)
		if err != nil {
			return nil, err
		}
		n = n.Canonical()
		items[i] = item{text: n.String(), name: n}
	}
	sort.SliceStable(items, func(i, j int) bool {
		return items[i].name.Compare(items[j].name) < 0
	})
	out := make([]string, len(items))
	for i := range items {
		out[i] = items[i].text
	}
	return out, nil
}

// SortNames lower-cases names in place and sorts them in canonical DNS order.
func SortNames(names []string) error {
	sorted, err := CanonicalNames(names)
	if err != nil {
		return err
	}
	copy(names, sorted)
	return nil
}
