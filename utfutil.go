package jsonstream

func hexDigitValue(b byte) (uint32, bool) {
	switch {
	case b >= '0' && b <= '9':
		return uint32(b - '0'), true
	case b >= 'a' && b <= 'f':
		return uint32(b-'a') + 10, true
	case b >= 'A' && b <= 'F':
		return uint32(b-'A') + 10, true
	default:
		return 0, false
	}
}

func parseHex4(value string) (uint16, bool) {
	if len(value) != 4 {
		return 0, false
	}
	var result uint32
	for i := 0; i < 4; i++ {
		digit, ok := hexDigitValue(value[i])
		if !ok {
			return 0, false
		}
		result = result<<4 | digit
	}
	return uint16(result), true
}

func combineSurrogates(high, low uint16) rune {
	return rune(0x10000 +
		(uint32(high)-uint32(0xD800))<<10 +
		(uint32(low) - uint32(0xDC00)))
}

func isHighSurrogate(value rune) bool {
	return value >= 0xD800 && value <= 0xDBFF
}

func isLowSurrogate(value rune) bool {
	return value >= 0xDC00 && value <= 0xDFFF
}
