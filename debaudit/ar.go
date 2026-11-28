package debaudit

import (
	"bytes"
	"errors"
	"fmt"
	"io"
)

// arMagic is the exact 8-byte magic of GNU/BSD ar archives.
const arMagic = "!<arch>\n"

// arHeaderSize is the fixed width in bytes of every ar member header.
const arHeaderSize = 60

// arMember is one parsed member of an ar archive.
type arMember struct {
	Name string
	Mode int64
	Size int64
	Data []byte
}

// parseAR performs a strict, ambiguity-free parse of a Debian ar archive.
//
// It rejects malformed numeric fields, members whose 2-byte even alignment
// padding is not a single '\n', and any trailing bytes that are not accounted
// for by a declared member header.
func parseAR(r io.Reader) ([]arMember, error) {
	raw, err := io.ReadAll(r)
	if err != nil {
		return nil, fmt.Errorf("ar: read archive: %w", err)
	}
	if len(raw) < len(arMagic) || string(raw[:len(arMagic)]) != arMagic {
		return nil, errors.New("ar: bad magic: expected \"!<arch>\\n\"")
	}

	off := len(arMagic)
	var members []arMember
	for off < len(raw) {
		if off%2 != 0 {
			return nil, fmt.Errorf("ar: member header at offset %d is not even-aligned", off)
		}
		if len(raw)-off < arHeaderSize {
			return nil, fmt.Errorf("ar: truncated member header at offset %d", off)
		}
		header := raw[off : off+arHeaderSize]
		off += arHeaderSize

		// 16-byte name field, space padded; Debian package members use no
		// special GNU/BSD name table markers.
		name := string(bytes.TrimRight(header[0:16], " "))
		if name == "" {
			return nil, errors.New("ar: empty member name")
		}
		for _, c := range name {
			if c < 0x20 || c == '/' {
				return nil, fmt.Errorf("ar: illegal member name %q", name)
			}
		}

		size, err := parseDecimalField(header[48:58], "size")
		if err != nil {
			return nil, fmt.Errorf("ar: member %q: %w", name, err)
		}
		mode, err := parseOctalField(header[40:48])
		if err != nil {
			return nil, fmt.Errorf("ar: member %q: %w", name, err)
		}
		if _, err := parseDecimalField(header[16:28], "mtime"); err != nil {
			return nil, fmt.Errorf("ar: member %q: %w", name, err)
		}
		if _, err := parseDecimalField(header[28:34], "uid"); err != nil {
			return nil, fmt.Errorf("ar: member %q: %w", name, err)
		}
		if _, err := parseDecimalField(header[34:40], "gid"); err != nil {
			return nil, fmt.Errorf("ar: member %q: %w", name, err)
		}
		if header[58] != '`' || header[59] != '\n' {
			return nil, fmt.Errorf("ar: member %q: bad header terminator", name)
		}

		if int64(len(raw)-off) < size {
			return nil, fmt.Errorf("ar: member %q: declared size %d exceeds remaining bytes", name, size)
		}
		data := raw[off : off+int(size)]
		off += int(size)

		// Odd-sized members are followed by exactly one '\n' padding byte so
		// the next header starts on an even boundary.
		if size%2 == 1 {
			if off >= len(raw) {
				return nil, fmt.Errorf("ar: member %q: missing alignment padding", name)
			}
			if raw[off] != '\n' {
				return nil, fmt.Errorf("ar: member %q: illegal alignment padding byte", name)
			}
			// A non-newline padding byte shifts every following header by one
			// byte; fail here rather than reinterpreting attacker bytes.
			if off+1 < len(raw) && off+1+arHeaderSize <= len(raw) &&
				!(raw[off+1+58] == '`' && raw[off+1+59] == '\n') {
				return nil, fmt.Errorf("ar: member %q: illegal alignment padding byte", name)
			}
			off++
		}

		members = append(members, arMember{
			Name: name,
			Mode: mode,
			Size: size,
			Data: append([]byte(nil), data...),
		})
	}

	if len(members) == 0 {
		return nil, errors.New("ar: archive contains no members")
	}
	return members, nil
}

// parseDecimalField parses a space-padded fixed-width unsigned decimal field.
func parseDecimalField(header []byte, label string) (int64, error) {
	text := string(bytes.TrimSpace(header))
	if text == "" {
		return 0, nil
	}
	var value int64
	for _, c := range text {
		if c < '0' || c > '9' {
			return 0, fmt.Errorf("illegal decimal %s field %q", label, text)
		}
		value = value*10 + int64(c-'0')
		if value < 0 {
			return 0, fmt.Errorf("%s field overflow", label)
		}
	}
	return value, nil
}

// parseOctalField parses a space-padded fixed-width unsigned octal field.
func parseOctalField(header []byte) (int64, error) {
	text := string(bytes.TrimSpace(header))
	if text == "" {
		return 0, nil
	}
	var value int64
	for _, c := range text {
		if c < '0' || c > '7' {
			return 0, fmt.Errorf("illegal octal mode field %q", text)
		}
		value = value*8 + int64(c-'0')
	}
	return value, nil
}

// arMemberKind classifies an ar member by its role in a Debian package.
type arMemberKind int

const (
	arUnknown arMemberKind = iota
	arDebianBinary
	arControlTar
	arDataTar
)

// classifyARMember maps an ar member name to its Debian package role.
func classifyARMember(name string) arMemberKind {
	switch {
	case name == "debian-binary":
		return arDebianBinary
	case name == "control.tar" || name == "control.tar.gz":
		return arControlTar
	case name == "data.tar" || name == "data.tar.gz":
		return arDataTar
	default:
		return arUnknown
	}
}
