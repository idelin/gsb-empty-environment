package woff2guard

// DecodeUIntBase128 decodes one WOFF2 UIntBase128 value from the start of
// data. It returns the decoded value and the number of bytes consumed.
func DecodeUIntBase128(data []byte) (uint32, int, error) {
	var value uint64
	for i := 0; i < 5; i++ {
		if i >= len(data) {
			return 0, i, &DecodeError{
				Code:    DefectUIntBase128Truncated,
				Offset:  i,
				Message: "continuation bit set but input ended",
			}
		}
		code := data[i]
		if i == 0 && code == 0x80 {
			return 0, 0, &DecodeError{
				Code:    DefectUIntBase128LeadingZero,
				Offset:  0,
				Message: "UIntBase128 must not start with 0x80",
			}
		}
		value = (value << 7) | uint64(code&0x7f)
		if code&0x80 == 0 {
			if value > 0xffffffff {
				return 0, i + 1, &DecodeError{
					Code:    DefectUIntBase128Overflow,
					Offset:  0,
					Message: "UIntBase128 value exceeds uint32",
				}
			}
			return uint32(value), i + 1, nil
		}
	}
	return 0, 5, &DecodeError{
		Code:    DefectUIntBase128TooLong,
		Offset:  0,
		Message: "UIntBase128 uses more than five bytes",
	}
}

// Decode255UInt16 decodes one WOFF2 255UInt16 value from the start of data.
// It enforces the canonical value ranges for the 253, 254, and 255 opcodes.
func Decode255UInt16(data []byte) (uint16, int, error) {
	if len(data) == 0 {
		return 0, 0, &DecodeError{
			Code:    Defect255UInt16Truncated,
			Offset:  0,
			Message: "missing 255UInt16 opcode",
		}
	}
	switch code := data[0]; code {
	case 253:
		if len(data) < 3 {
			return 0, len(data), &DecodeError{
				Code:    Defect255UInt16Truncated,
				Offset:  0,
				Message: "253 opcode requires a two-byte payload",
			}
		}
		value := uint16(data[1])<<8 | uint16(data[2])
		if value < 765 {
			return 0, 3, &DecodeError{
				Code:    Defect255UInt16NonCanonical,
				Offset:  0,
				Message: "values below 765 must not use the 253 opcode",
			}
		}
		return value, 3, nil
	case 254:
		if len(data) < 2 {
			return 0, len(data), &DecodeError{
				Code:    Defect255UInt16Truncated,
				Offset:  0,
				Message: "254 opcode requires a one-byte payload",
			}
		}
		return uint16(data[1]) + 253, 2, nil
	case 255:
		if len(data) < 2 {
			return 0, len(data), &DecodeError{
				Code:    Defect255UInt16Truncated,
				Offset:  0,
				Message: "255 opcode requires a one-byte payload",
			}
		}
		return uint16(data[1]) + 509, 2, nil
	default:
		return uint16(code), 1, nil
	}
}
