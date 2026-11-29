package rpki

import "math/big"

// Minimal DER encoder used only by tests to construct both valid fixtures
// and deliberately malformed encodings.

func derLength(n int) []byte {
	if n < 0x80 {
		return []byte{byte(n)}
	}
	var body []byte
	for n > 0 {
		body = append([]byte{byte(n & 0xff)}, body...)
		n >>= 8
	}
	return append([]byte{0x80 | byte(len(body))}, body...)
}

func derTLV(tag byte, value []byte) []byte {
	out := []byte{tag}
	out = append(out, derLength(len(value))...)
	return append(out, value...)
}

func derSequence(parts ...[]byte) []byte {
	return derTLV(0x30, derConcat(parts...))
}

func derSet(parts ...[]byte) []byte {
	return derTLV(0x31, derConcat(parts...))
}

func derContext(tag int, constructed bool, value []byte) []byte {
	var id byte = 0x80 | byte(tag)
	if constructed {
		id |= 0x20
	}
	return derTLV(id, value)
}

func derOID(value []byte) []byte {
	return derTLV(0x06, value)
}

func derOctetString(value []byte) []byte {
	return derTLV(0x04, value)
}

func derBitString(data []byte) []byte {
	return derTLV(0x03, append([]byte{0x00}, data...))
}

func derIA5String(s string) []byte {
	return derTLV(0x16, []byte(s))
}

func derGeneralizedTime(t string) []byte {
	return derTLV(0x18, []byte(t))
}

func derUTCTime(t string) []byte {
	return derTLV(0x17, []byte(t))
}

func derBoolean(v bool) []byte {
	if v {
		return derTLV(0x01, []byte{0xff})
	}
	return derTLV(0x01, []byte{0x00})
}

func derInteger(n *big.Int) []byte {
	var body []byte
	if n.Sign() >= 0 {
		body = n.Bytes()
		if len(body) == 0 {
			body = []byte{0x00}
		}
		// Prepend 0x00 when the high bit would make it look negative.
		if body[0]&0x80 != 0 {
			body = append([]byte{0x00}, body...)
		}
	} else {
		// Two's complement minimal encoding for negatives.
		plus1 := new(big.Int).Neg(n)
		plus1.Sub(plus1, big.NewInt(1))
		body = plus1.Bytes()
		for i := range body {
			body[i] ^= 0xff
		}
		if len(body) == 0 || body[0]&0x80 == 0 {
			body = append([]byte{0xff}, body...)
		}
	}
	return derTLV(0x02, body)
}

func derInt64(n int64) []byte {
	return derInteger(big.NewInt(n))
}

func derConcat(parts ...[]byte) []byte {
	var out []byte
	for _, p := range parts {
		out = append(out, p...)
	}
	return out
}

// derSetSorted sorts member TLVs lexicographically as required by DER.
func derSetSorted(members ...[]byte) []byte {
	for i := 1; i < len(members); i++ {
		for j := i; j > 0 && string(members[j-1]) > string(members[j]); j-- {
			members[j-1], members[j] = members[j], members[j-1]
		}
	}
	return derSet(members...)
}

// withNonCanonicalLength replaces the first length octet after the tag
// with an equivalent long-form encoding (for negative tests).
func withNonCanonicalLength(der []byte) []byte {
	out := make([]byte, len(der)+2)
	out[0] = der[0]
	contentLen := len(der) - 2
	out[1] = 0x81
	out[2] = byte(contentLen)
	copy(out[3:], der[2:])
	return out
}

// withIndefiniteLength rewrites the outer length to the BER indefinite form.
func withIndefiniteLength(der []byte) []byte {
	out := make([]byte, 0, len(der)+2)
	out = append(out, der[0], 0x80)
	out = append(out, der[2:]...)
	out = append(out, 0x00, 0x00)
	return out
}
