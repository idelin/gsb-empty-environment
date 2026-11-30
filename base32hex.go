package dnssec

import "fmt"

const base32HexAlphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUV"

// EncodeBase32Hex returns the RFC 4648 extended-hex base32 encoding without
// padding, as required for NSEC3 owner names and next-hashed fields.
func EncodeBase32Hex(src []byte) string {
	if len(src) == 0 {
		return ""
	}
	out := make([]byte, 0, (len(src)*8+4)/5)
	var acc uint32
	var bits uint
	for _, b := range src {
		acc = acc<<8 | uint32(b)
		bits += 8
		for bits >= 5 {
			bits -= 5
			out = append(out, base32HexAlphabet[(acc>>bits)&0x1f])
		}
	}
	if bits != 0 {
		out = append(out, base32HexAlphabet[(acc<<(5-bits))&0x1f])
	}
	return string(out)
}

// DecodeBase32Hex decodes unpadded RFC 4648 extended-hex base32.  Lower-case
// input is accepted; padding and non-zero trailing bits are rejected.
func DecodeBase32Hex(src string) ([]byte, error) {
	if len(src) == 0 {
		return []byte{}, nil
	}
	switch len(src) % 8 {
	case 1, 3, 6:
		return nil, fmt.Errorf("%w: impossible unpadded length %d", ErrInvalidBase32Hex, len(src))
	}

	out := make([]byte, 0, len(src)*5/8)
	var acc uint32
	var bits uint
	for i := 0; i < len(src); i++ {
		c := src[i]
		var v uint32
		switch {
		case c >= '0' && c <= '9':
			v = uint32(c - '0')
		case c >= 'A' && c <= 'V':
			v = uint32(c-'A') + 10
		case c >= 'a' && c <= 'v':
			v = uint32(c-'a') + 10
		default:
			return nil, fmt.Errorf("%w: byte %q at %d", ErrInvalidBase32Hex, c, i)
		}
		acc = acc<<5 | v
		bits += 5
		if bits >= 8 {
			bits -= 8
			out = append(out, byte(acc>>bits))
			acc &= (1 << bits) - 1
		}
	}
	if bits != 0 && acc != 0 {
		return nil, fmt.Errorf("%w: non-zero trailing bits", ErrInvalidBase32Hex)
	}
	return out, nil
}

// Base32HexEncode is an alias for EncodeBase32Hex.
func Base32HexEncode(src []byte) string { return EncodeBase32Hex(src) }

// Base32HexDecode is an alias for DecodeBase32Hex.
func Base32HexDecode(src string) ([]byte, error) { return DecodeBase32Hex(src) }
