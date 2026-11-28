package nsec3

import (
	"errors"
	"fmt"
	"strconv"
	"strings"
)

// ErrInvalidName is returned when a domain name cannot be represented as an
// uncompressed DNS wire-format name.
var ErrInvalidName = errors.New("nsec3: invalid domain name")

// domainName is an absolute DNS name. Labels are stored in canonical form:
// ASCII letters are lower case and the root label is implicit.
type domainName struct {
	labels [][]byte
}

func parseName(s string) (domainName, error) {
	if s == "" || s == "." {
		return domainName{}, nil
	}

	var labels [][]byte
	label := make([]byte, 0, 16)

	flush := func() error {
		if len(label) == 0 {
			return fmt.Errorf("%w: empty label", ErrInvalidName)
		}
		if len(label) > 63 {
			return fmt.Errorf("%w: label exceeds 63 octets", ErrInvalidName)
		}
		for i, b := range label {
			if b >= 'A' && b <= 'Z' {
				label[i] = b + ('a' - 'A')
			}
		}
		labels = append(labels, append([]byte(nil), label...))
		label = label[:0]
		return nil
	}

	for i := 0; i < len(s); i++ {
		switch s[i] {
		case '.':
			if err := flush(); err != nil {
				return domainName{}, err
			}
		case '\\':
			if i+1 >= len(s) {
				return domainName{}, fmt.Errorf("%w: trailing escape", ErrInvalidName)
			}
			if i+3 < len(s) &&
				s[i+1] >= '0' && s[i+1] <= '9' &&
				s[i+2] >= '0' && s[i+2] <= '9' &&
				s[i+3] >= '0' && s[i+3] <= '9' {
				v, _ := strconv.Atoi(s[i+1 : i+4])
				if v > 255 {
					return domainName{}, fmt.Errorf("%w: escape out of range", ErrInvalidName)
				}
				label = append(label, byte(v))
				i += 3
				continue
			}
			label = append(label, s[i+1])
			i++
		default:
			label = append(label, s[i])
		}
	}

	// A final dot is an optional absolute-name terminator. No final dot is
	// also accepted and treated as absolute, which is conventional for zone
	// and query names passed to a library.
	if len(label) != 0 {
		if err := flush(); err != nil {
			return domainName{}, err
		}
	} else if len(s) > 0 && s[len(s)-1] != '.' {
		return domainName{}, fmt.Errorf("%w: empty trailing label", ErrInvalidName)
	}

	n := domainName{labels: labels}
	if len(n.wire()) > 255 {
		return domainName{}, fmt.Errorf("%w: name exceeds 255 wire octets", ErrInvalidName)
	}
	return n, nil
}

func (n domainName) wire() []byte {
	size := 1
	for _, label := range n.labels {
		size += 1 + len(label)
	}
	wire := make([]byte, 0, size)
	for _, label := range n.labels {
		wire = append(wire, byte(len(label)))
		wire = append(wire, label...)
	}
	wire = append(wire, 0)
	return wire
}

func (n domainName) key() string {
	return string(n.wire())
}

func (n domainName) equal(other domainName) bool {
	if len(n.labels) != len(other.labels) {
		return false
	}
	for i := range n.labels {
		if string(n.labels[i]) != string(other.labels[i]) {
			return false
		}
	}
	return true
}

func (n domainName) parent() (domainName, bool) {
	if len(n.labels) == 0 {
		return domainName{}, false
	}
	labels := make([][]byte, len(n.labels)-1)
	for i := range labels {
		labels[i] = n.labels[i+1]
	}
	return domainName{labels: labels}, true
}

func (n domainName) isSubdomainOf(apex domainName) bool {
	if len(n.labels) < len(apex.labels) {
		return false
	}
	offset := len(n.labels) - len(apex.labels)
	for i := range apex.labels {
		if string(n.labels[offset+i]) != string(apex.labels[i]) {
			return false
		}
	}
	return true
}

func (n domainName) strictSubdomainOf(apex domainName) bool {
	return n.isSubdomainOf(apex) && !n.equal(apex)
}

func (n domainName) appendLabel(label string) (domainName, error) {
	if label == "" || len(label) > 63 {
		return domainName{}, fmt.Errorf("%w: invalid label", ErrInvalidName)
	}
	b := []byte(label)
	labels := make([][]byte, 0, len(n.labels)+1)
	labels = append(labels, append([]byte(nil), b...))
	labels = append(labels, n.labels...)
	return domainName{labels: labels}, nil
}

func (n domainName) wildcard() (domainName, error) {
	return n.appendLabel("*")
}

// nextCloser returns the suffix of qname that is exactly one label longer
// than ce. Both names must be canonical and ce must be an ancestor of qname.
func nextCloser(qname, ce domainName) (domainName, error) {
	if !qname.strictSubdomainOf(ce) {
		return domainName{}, fmt.Errorf("%w: closest encloser is not a strict ancestor", ErrInvalidName)
	}
	start := len(qname.labels) - len(ce.labels) - 1
	if start < 0 {
		return domainName{}, fmt.Errorf("%w: invalid next closer name", ErrInvalidName)
	}
	labels := make([][]byte, len(qname.labels)-start)
	for i := range labels {
		labels[i] = qname.labels[start+i]
	}
	return domainName{labels: labels}, nil
}

func (n domainName) String() string {
	if len(n.labels) == 0 {
		return "."
	}
	parts := make([]string, len(n.labels))
	for i, label := range n.labels {
		parts[i] = escapeLabel(label)
	}
	return strings.Join(parts, ".")
}

func escapeLabel(label []byte) string {
	var b strings.Builder
	for _, c := range label {
		switch {
		case c == '.' || c == '\\':
			b.WriteByte('\\')
			b.WriteByte(c)
		case c < 0x21 || c > 0x7e:
			fmt.Fprintf(&b, "\\%03d", c)
		default:
			b.WriteByte(c)
		}
	}
	return b.String()
}

// CanonicalWireName converts a presentation-format DNS name to an
// uncompressed canonical wire-format name. ASCII labels are lower-cased as
// required by the DNSSEC canonical form. A trailing dot is optional.
func CanonicalWireName(name string) ([]byte, error) {
	n, err := parseName(name)
	if err != nil {
		return nil, err
	}
	return n.wire(), nil
}

// CanonicalName returns the normalized presentation form of a DNS name.
func CanonicalName(name string) (string, error) {
	n, err := parseName(name)
	if err != nil {
		return "", err
	}
	return n.String(), nil
}

// NextCloserName returns the ancestor of qname exactly one label below the
// supplied closest encloser.
func NextCloserName(qname, closestEncloser string) (string, error) {
	q, err := parseName(qname)
	if err != nil {
		return "", err
	}
	ce, err := parseName(closestEncloser)
	if err != nil {
		return "", err
	}
	nc, err := nextCloser(q, ce)
	if err != nil {
		return "", err
	}
	return nc.String(), nil
}

// WildcardName returns *.<name>.
func WildcardName(name string) (string, error) {
	n, err := parseName(name)
	if err != nil {
		return "", err
	}
	wildcard, err := n.wildcard()
	if err != nil {
		return "", err
	}
	return wildcard.String(), nil
}
