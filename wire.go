package certverify

import (
	"encoding/binary"
	"fmt"
)

// wireReader reads OpenSSH wire-format values from an immutable input slice.
// Every read is bounds checked before any bytes are interpreted.
type wireReader struct {
	data []byte
	off  int
}

func (r *wireReader) remaining() int {
	return len(r.data) - r.off
}

func (r *wireReader) readString() ([]byte, error) {
	if r.off > len(r.data)-4 {
		return nil, fmt.Errorf("%w: truncated string length", ErrMalformedCertificate)
	}
	n := binary.BigEndian.Uint32(r.data[r.off : r.off+4])
	r.off += 4
	if uint64(n) > uint64(len(r.data)-r.off) {
		return nil, fmt.Errorf("%w: string length %d exceeds remaining data", ErrMalformedCertificate, n)
	}
	start := r.off
	r.off += int(n)
	return r.data[start:r.off], nil
}

func (r *wireReader) readUint32() (uint32, error) {
	if r.off > len(r.data)-4 {
		return 0, fmt.Errorf("%w: truncated uint32", ErrMalformedCertificate)
	}
	v := binary.BigEndian.Uint32(r.data[r.off : r.off+4])
	r.off += 4
	return v, nil
}

func (r *wireReader) readUint64() (uint64, error) {
	if r.off > len(r.data)-8 {
		return 0, fmt.Errorf("%w: truncated uint64", ErrMalformedCertificate)
	}
	v := binary.BigEndian.Uint64(r.data[r.off : r.off+8])
	r.off += 8
	return v, nil
}

func (r *wireReader) done() error {
	if r.off != len(r.data) {
		return fmt.Errorf("%w: %d unconsumed trailing bytes", ErrMalformedCertificate, len(r.data)-r.off)
	}
	return nil
}

func encodeString(v []byte) []byte {
	out := make([]byte, 4+len(v))
	binary.BigEndian.PutUint32(out[:4], uint32(len(v)))
	copy(out[4:], v)
	return out
}

func appendString(dst []byte, v []byte) []byte {
	return append(dst, encodeString(v)...)
}

func appendUint32(dst []byte, v uint32) []byte {
	return append(dst, byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

func appendUint64(dst []byte, v uint64) []byte {
	return append(dst,
		byte(v>>56), byte(v>>48), byte(v>>40), byte(v>>32),
		byte(v>>24), byte(v>>16), byte(v>>8), byte(v))
}

// parseOptions parses the name/value table used for critical options and
// extensions. OpenSSH requires names to be unique and lexicographically
// ordered; rejecting anything else prevents ambiguous policy interpretation.
func parseOptions(raw []byte, field string) (map[string]string, error) {
	options := make(map[string]string)
	r := &wireReader{data: raw}
	var previous string
	first := true

	for r.remaining() > 0 {
		nameBytes, err := r.readString()
		if err != nil {
			return nil, err
		}
		name := string(nameBytes)
		if name == "" {
			return nil, fmt.Errorf("%w: empty %s name", ErrMalformedCertificate, field)
		}
		if !first && name < previous {
			return nil, fmt.Errorf("%w: %s names are not lexicographically ordered", ErrMalformedCertificate, field)
		}
		if !first && name == previous {
			return nil, fmt.Errorf("%w: duplicate %s name %q", ErrMalformedCertificate, field, name)
		}

		valueBytes, err := r.readString()
		if err != nil {
			return nil, err
		}
		options[name] = string(valueBytes)
		previous = name
		first = false
	}

	return options, nil
}
