package nsec3

import (
	"errors"
	"fmt"
)

const base32HexAlphabet = "0123456789ABCDEFGHIJKLMNOPQRSTUV"

// ErrInvalidBase32Hex is returned for malformed or non-canonical Base32Hex.
var ErrInvalidBase32Hex = errors.New("nsec3: invalid base32hex")

var base32HexValue = func() [256]int16 {
	var table [256]int16
	for i := range table {
		table[i] = -1
	}
	for i := 0; i < len(base32HexAlphabet); i++ {
		table[base32HexAlphabet[i]] = int16(i)
	}
	for c := byte('a'); c <= 'z'; c++ {
		if v := table[c-'a'+'A']; v >= 0 {
			table[c] = v
		}
	}
	return table
}()

// Base32HexEncode implements unpadded RFC 4648 Base32Hex encoding using the
// alphabet 0-9A-V. NSEC3 hash labels always encode to 32 characters.
func Base32HexEncode(data []byte) string {
	out := make([]byte, 0, (len(data)*8+4)/5)
	var acc uint32
	var bits uint
	for _, b := range data {
		acc = (acc << 8) | uint32(b)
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

// Base32HexDecode decodes unpadded RFC 4648 Base32Hex. Lower-case input is
// accepted because DNS names are case insensitive; padding is rejected
// because NSEC3 uses the unpadded form.
func Base32HexDecode(s string) ([]byte, error) {
	if len(s) == 0 {
		return nil, nil
	}
	if len(s)%8 == 1 || len(s)%8 == 3 || len(s)%8 == 6 {
		return nil, fmt.Errorf("%w: invalid unpadded length", ErrInvalidBase32Hex)
	}

	out := make([]byte, 0, len(s)*5/8)
	var acc uint32
	var bits uint
	for i := 0; i < len(s); i++ {
		v := base32HexValue[s[i]]
		if v < 0 {
			return nil, fmt.Errorf("%w: bad character at offset %d", ErrInvalidBase32Hex, i)
		}
		acc = (acc << 5) | uint32(v)
		bits += 5
		if bits >= 8 {
			bits -= 8
			out = append(out, byte(acc>>bits))
			if bits == 0 {
				acc = 0
			} else {
				acc &= (1 << bits) - 1
			}
		}
	}
	if bits != 0 && acc != 0 {
		return nil, fmt.Errorf("%w: non-zero trailing bits", ErrInvalidBase32Hex)
	}
	return out, nil
}

// EncodeBase32Hex is an alias for Base32HexEncode.
func EncodeBase32Hex(data []byte) string { return Base32HexEncode(data) }

// DecodeBase32Hex is an alias for Base32HexDecode.
func DecodeBase32Hex(s string) ([]byte, error) { return Base32HexDecode(s) }
