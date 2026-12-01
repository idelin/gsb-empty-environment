package dnsmsg

import "strings"

const (
	maxNameOctets  = 255
	maxLabelOctets = 63
	// maxPointers bounds compression chains. Real messages never come close;
	// the limit makes pointer-flood attacks cheap to reject.
	maxPointers = 127
)

// asciiLower returns the ASCII lower-cased form of s without allocating when
// the string already contains no upper-case ASCII letters.
func asciiLower(s string) string {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c >= 'A' && c <= 'Z' {
			b := make([]byte, len(s))
			copy(b, s[:i])
			for j := i; j < len(s); j++ {
				c := s[j]
				if c >= 'A' && c <= 'Z' {
					c += 'a' - 'A'
				}
				b[j] = c
			}
			return string(b)
		}
	}
	return s
}

// equalName reports whether two presentation-form names are equal per
// RFC 4343 (ASCII case-insensitive).
func equalName(a, b string) bool {
	return asciiLower(a) == asciiLower(b)
}

// splitLabels breaks a presentation-form name into its raw labels.
// "." and "" both denote the root.
func splitLabels(name string) ([]string, error) {
	if name == "" || name == "." {
		return nil, nil
	}
	if strings.HasSuffix(name, ".") {
		name = name[:len(name)-1]
	}
	labels := strings.Split(name, ".")
	wireLen := 0
	for _, label := range labels {
		if len(label) == 0 {
			return nil, ErrInvalidName
		}
		if len(label) > maxLabelOctets {
			return nil, ErrLabelTooLong
		}
		wireLen += 1 + len(label)
	}
	wireLen++ // terminating zero octet
	if wireLen > maxNameOctets {
		return nil, ErrNameTooLong
	}
	return labels, nil
}

// parseName decodes a (possibly compressed) name starting at off. It returns
// the presentation-form name preserving original casing and the offset just
// past the name as encoded at off (compression pointers end the name, so the
// returned offset is off+2 in that case).
func parseName(msg []byte, off int) (string, int, error) {
	var b strings.Builder
	nameLen := 0
	pos := off
	pointers := 0
	jumped := false
	next := off
	visited := make(map[int]struct{})
	visited[off] = struct{}{}

	for {
		if pos >= len(msg) {
			return "", 0, ErrTruncated
		}
		length := int(msg[pos])
		switch {
		case length == 0:
			pos++
			if !jumped {
				next = pos
			}
			if nameLen == 0 {
				return ".", next, nil
			}
			return b.String(), next, nil

		case length&0xC0 == 0xC0:
			if pos+1 >= len(msg) {
				return "", 0, ErrTruncated
			}
			target := (int(length&0x3F) << 8) | int(msg[pos+1])
			// Range is checked before direction so a target beyond the
			// message always reports as out-of-range regardless of where
			// the pointer sits.
			if target >= len(msg) {
				return "", 0, ErrPointerOutOfRange
			}
			// Cycle detection runs before the direction check so a
			// multi-hop loop that revisits any earlier offset is reported
			// as a loop even when its closing edge is forward.
			if _, seen := visited[target]; seen {
				return "", 0, ErrPointerLoop
			}
			// Pointers must point strictly backwards relative to where the
			// pointer itself appears. This rejects self loops and
			// first-time forward pointers.
			if target >= pos {
				return "", 0, ErrForwardPointer
			}
			pointers++
			if pointers > maxPointers {
				return "", 0, ErrTooManyPointers
			}
			visited[target] = struct{}{}
			if !jumped {
				next = pos + 2
				jumped = true
			}
			pos = target

		case length&0xC0 != 0:
			// 01 and 10 prefixes (0x40-0xBF outside the pointer range) are
			// reserved label types (RFC 2671 / 6891).
			return "", 0, ErrReservedLabelType

		case length > maxLabelOctets:
			// Unreachable for single-octet labels given the prefix checks,
			// but kept so the 63-octet bound is explicit.
			return "", 0, ErrLabelTooLong

		default:
			if length > maxLabelOctets {
				return "", 0, ErrLabelTooLong
			}
			if pos+1+length > len(msg) {
				return "", 0, ErrTruncated
			}
			nameLen += 1 + length
			if nameLen > maxNameOctets {
				return "", 0, ErrNameTooLong
			}
			if b.Len() > 0 {
				b.WriteByte('.')
			}
			b.Write(msg[pos+1 : pos+1+length])
			pos += 1 + length
		}
	}
}

// wireWriter accumulates an encoded DNS message and maintains the compression
// table. Keys are lower-cased name suffixes mapped to the absolute offset of
// their first encoded label, so matching is case-insensitive while emitted
// labels keep their original spelling.
type wireWriter struct {
	buf         []byte
	compression map[string]int
	noCompress  bool
}

func newWireWriter(capHint int) *wireWriter {
	return &wireWriter{
		buf:         make([]byte, 0, capHint),
		compression: make(map[string]int),
	}
}

func (w *wireWriter) writeByte(b byte) {
	w.buf = append(w.buf, b)
}

func (w *wireWriter) writeUint16(v uint16) {
	w.buf = append(w.buf, byte(v>>8), byte(v))
}

func (w *wireWriter) writeUint32(v uint32) {
	w.buf = append(w.buf, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

func (w *wireWriter) writeBytes(b []byte) {
	w.buf = append(w.buf, b...)
}

// writeName appends name using compression when enabled. Every suffix that is
// written literally is registered in the compression table for later names.
func (w *wireWriter) writeName(name string) error {
	labels, err := splitLabels(name)
	if err != nil {
		return err
	}
	if len(labels) == 0 {
		w.writeByte(0)
		return nil
	}

	if !w.noCompress {
		// Find the longest (deepest) suffix already present in the table.
		for i := 0; i < len(labels); i++ {
			suffix := strings.ToLower(strings.Join(labels[i:], "."))
			if ptr, ok := w.compression[suffix]; ok {
				if ptr > 0x3FFF {
					// Offsets above 16383 cannot be encoded in a pointer.
					break
				}
				w.writeLiteralPrefix(labels[:i])
				w.writeUint16(0xC000 | uint16(ptr))
				return nil
			}
		}
	}

	w.writeLiteralPrefix(labels)
	w.writeByte(0)
	return nil
}

// writeLiteralPrefix writes labels verbatim, registering each suffix.
func (w *wireWriter) writeLiteralPrefix(labels []string) {
	if w.noCompress {
		for _, label := range labels {
			w.writeByte(byte(len(label)))
			w.writeBytes([]byte(label))
		}
		return
	}
	if w.compression == nil {
		w.compression = make(map[string]int)
	}
	for i, label := range labels {
		offset := len(w.buf)
		suffix := strings.ToLower(strings.Join(labels[i:], "."))
		if _, exists := w.compression[suffix]; !exists && offset <= 0x3FFF {
			w.compression[suffix] = offset
		}
		w.writeByte(byte(len(label)))
		w.writeBytes([]byte(label))
	}
}
