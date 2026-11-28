package paseto

import (
	"encoding/binary"
)

// PAE implements the PASETO Pre-Authentication Encoding exactly as specified:
//
//	PAE(pieces) = le64(len(pieces))
//	              || for each piece: le64(len(piece)) || piece
//
// Every piece is explicitly length-prefixed with a 64-bit little-endian
// integer, so two different segmentations of the same byte stream can never
// collide: the piece count and every boundary are part of the encoded input.
func PAE(pieces [][]byte) []byte {
	out := make([]byte, 0, 8*(1+len(pieces)))
	var header [8]byte
	binary.LittleEndian.PutUint64(header[:], uint64(len(pieces)))
	out = append(out, header[:]...)
	for _, piece := range pieces {
		binary.LittleEndian.PutUint64(header[:], uint64(len(piece)))
		out = append(out, header[:]...)
		out = append(out, piece...)
	}
	return out
}

// b64Alphabet maps every possible byte to its 6-bit base64url value, or 0xff
// when the byte is outside the unpadded base64url alphabet.
var b64Alphabet = func() [256]byte {
	var t [256]byte
	for i := range t {
		t[i] = 0xff
	}
	const enc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
	for i := 0; i < len(enc); i++ {
		t[enc[i]] = byte(i)
	}
	return t
}()

// base64URLDecode is a strict unpadded base64url decoder. It rejects:
//   - empty input,
//   - any '=' padding character,
//   - any whitespace or non-alphabet byte,
//   - non-canonical trailing bits (unused low bits must be zero),
//   - input whose length modulo 4 is 1 (no valid base64 string has it).
//
// The checks are implemented explicitly instead of delegating to the standard
// library so every smuggling variant produces a well-defined failure.
func base64URLDecode(src []byte) ([]byte, error) {
	if len(src) == 0 {
		return nil, ErrInvalidBase64URL
	}
	for _, b := range src {
		// '=' and whitespace are simply not in the alphabet, but call them out
		// explicitly to guarantee they are never silently accepted.
		if b == '=' || b == ' ' || b == '\t' || b == '\n' || b == '\r' || b == '\v' || b == '\f' {
			return nil, ErrInvalidBase64URL
		}
		if b64Alphabet[b] == 0xff {
			return nil, ErrInvalidBase64URL
		}
	}

	rem := len(src) % 4
	if rem == 1 {
		return nil, ErrInvalidBase64URL
	}

	dstLen := (len(src) / 4) * 3
	switch rem {
	case 2:
		dstLen += 1
	case 3:
		dstLen += 2
	}
	dst := make([]byte, 0, dstLen)

	for len(src) >= 4 {
		v0, v1, v2, v3 := b64Alphabet[src[0]], b64Alphabet[src[1]], b64Alphabet[src[2]], b64Alphabet[src[3]]
		dst = append(dst, v0<<2|v1>>4)
		dst = append(dst, v1<<4|v2>>2)
		dst = append(dst, v2<<6|v3)
		src = src[4:]
	}

	switch rem {
	case 0:
	case 2:
		v0, v1 := b64Alphabet[src[0]], b64Alphabet[src[1]]
		// The low 4 bits of the second symbol are unused and must be zero.
		if v1&0x0f != 0 {
			return nil, ErrInvalidBase64URL
		}
		dst = append(dst, v0<<2|v1>>4)
	case 3:
		v0, v1, v2 := b64Alphabet[src[0]], b64Alphabet[src[1]], b64Alphabet[src[2]]
		// The low 2 bits of the third symbol are unused and must be zero.
		if v2&0x03 != 0 {
			return nil, ErrInvalidBase64URL
		}
		dst = append(dst, v0<<2|v1>>4)
		dst = append(dst, v1<<4|v2>>2)
	}

	return dst, nil
}

// base64URLEncode encodes data without '=' padding (PASETO/PASERK format).
func base64URLEncode(src []byte) string {
	const enc = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_"
	if len(src) == 0 {
		return ""
	}
	dst := make([]byte, 0, ((len(src)+2)/3)*4)
	for len(src) >= 3 {
		v := uint(src[0])<<16 | uint(src[1])<<8 | uint(src[2])
		dst = append(dst, enc[(v>>18)&0x3f], enc[(v>>12)&0x3f], enc[(v>>6)&0x3f], enc[v&0x3f])
		src = src[3:]
	}
	switch len(src) {
	case 1:
		v := uint(src[0]) << 16
		dst = append(dst, enc[(v>>18)&0x3f], enc[(v>>12)&0x3f])
	case 2:
		v := uint(src[0])<<16 | uint(src[1])<<8
		dst = append(dst, enc[(v>>18)&0x3f], enc[(v>>12)&0x3f], enc[(v>>6)&0x3f])
	}
	return string(dst)
}
