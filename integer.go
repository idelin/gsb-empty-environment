package qpack

// DecodePrefixInt decodes an RFC 7541/9204 prefix integer. The top bits of
// src[0] belong to the instruction; only prefixBits low bits are consumed.
func DecodePrefixInt(src []byte, prefixBits uint8) (uint64, int, error) {
	if prefixBits == 0 || prefixBits > 8 {
		return 0, 0, ErrInvalidPrefix
	}
	if len(src) == 0 {
		return 0, 0, ErrNeedMoreData
	}

	mask := uint64((1 << prefixBits) - 1)
	value := uint64(src[0]) & mask
	if value < mask {
		return value, 1, nil
	}

	shift := uint(0)
	for i := 1; i < len(src); i++ {
		b := src[i]
		if shift >= 64 {
			return 0, 0, ErrIntegerOverflow
		}
		chunk := uint64(b & 0x7f)
		if chunk > (^uint64(0)-value)>>shift {
			return 0, 0, ErrIntegerOverflow
		}
		value += chunk << shift
		if b&0x80 == 0 {
			return value, i + 1, nil
		}
		shift += 7
	}
	return 0, 0, ErrNeedMoreData
}

// EncodePrefixInt appends an integer encoded with the supplied prefix width.
func EncodePrefixInt(dst []byte, prefixBits uint8, value uint64) ([]byte, error) {
	return AppendPrefixedInt(dst, 0, prefixBits, value)
}

// AppendPrefixedInt appends a prefix integer whose high instruction bits are
// already present in first.
func AppendPrefixedInt(dst []byte, first byte, prefixBits uint8, value uint64) ([]byte, error) {
	if prefixBits == 0 || prefixBits > 8 {
		return dst, ErrInvalidPrefix
	}
	mask := uint64((1 << prefixBits) - 1)
	if value < mask {
		return append(dst, first|byte(value)), nil
	}

	dst = append(dst, first|byte(mask))
	value -= mask
	for value >= 128 {
		dst = append(dst, byte(value)|0x80)
		value >>= 7
	}
	return append(dst, byte(value)), nil
}

// String encoding -----------------------------------------------------------

// EncodeString appends a QPACK string. If huffman is true and the Huffman
// representation is shorter, the Huffman representation is used.
func EncodeString(dst []byte, value string, huffman bool) ([]byte, error) {
	if huffman && HuffmanEncodeLength(value) < uint64(len(value)) {
		encoded := HuffmanEncode(value)
		var err error
		dst, err = AppendPrefixedInt(dst, 0x80, 7, uint64(len(encoded)))
		if err != nil {
			return dst, err
		}
		return append(dst, encoded...), nil
	}
	var err error
	dst, err = AppendPrefixedInt(dst, 0, 7, uint64(len(value)))
	if err != nil {
		return dst, err
	}
	return append(dst, value...), nil
}

// DecodeString decodes one QPACK string and returns its bytes and wire length.
func DecodeString(src []byte) ([]byte, int, error) {
	if len(src) == 0 {
		return nil, 0, ErrNeedMoreData
	}
	huffman := src[0]&0x80 != 0
	length, n, err := DecodePrefixInt(src, 7)
	if err != nil {
		return nil, 0, err
	}
	if length > uint64(len(src)-n) {
		return nil, 0, ErrNeedMoreData
	}
	end := n + int(length)
	if huffman {
		decoded, err := HuffmanDecode(src[n:end])
		if err != nil {
			return nil, 0, err
		}
		return decoded, end, nil
	}
	return src[n:end], end, nil
}

// DecodeStringToString is a convenience wrapper around DecodeString.
func DecodeStringToString(src []byte) (string, int, error) {
	value, n, err := DecodeString(src)
	if err != nil {
		return "", 0, err
	}
	return string(value), n, nil
}
