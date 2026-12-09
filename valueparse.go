package toml

import (
	"bytes"
	"math"
	"strconv"
)

func parseScalarToken(token []byte, pos Position) (Value, *ParseError) {
	if bytes.Equal(token, []byte("true")) {
		return Value{Kind: ValueBoolean, Boolean: true}, nil
	}
	if bytes.Equal(token, []byte("false")) {
		return Value{Kind: ValueBoolean, Boolean: false}, nil
	}
	if looksLikeDate(token) {
		return parseDateTimeToken(token, pos)
	}
	if looksLikeTime(token) {
		return parseLocalTimeToken(token, pos)
	}
	if looksLikeFloat(token) {
		return parseFloatToken(token, pos)
	}
	return parseIntegerToken(token, pos)
}

func posAt(start Position, index int) Position {
	return Position{
		Offset: start.Offset + int64(index),
		Line:   start.Line,
		Column: start.Column + index,
	}
}

func tokenError(start Position, index int, message string) *ParseError {
	return &ParseError{Position: posAt(start, index), Message: message}
}

func looksLikeDate(s []byte) bool {
	if len(s) < 5 {
		return false
	}
	for i := 0; i < 4; i++ {
		if s[i] < '0' || s[i] > '9' {
			return false
		}
	}
	return s[4] == '-'
}

func looksLikeTime(s []byte) bool {
	return len(s) >= 3 && s[0] >= '0' && s[0] <= '9' &&
		s[1] >= '0' && s[1] <= '9' && s[2] == ':'
}

func looksLikeFloat(s []byte) bool {
	i := 0
	if i < len(s) && (s[i] == '+' || s[i] == '-') {
		i++
	}
	if i >= len(s) {
		return false
	}
	if s[i] == '0' && i+1 < len(s) {
		switch s[i+1] {
		case 'x', 'o', 'b':
			return false
		}
	}
	if bytes.Equal(s[i:], []byte("inf")) || bytes.Equal(s[i:], []byte("nan")) {
		return true
	}
	for j := i; j < len(s); j++ {
		if s[j] == '.' || s[j] == 'e' || s[j] == 'E' {
			return true
		}
	}
	return false
}

func parseIntegerToken(s []byte, pos Position) (Value, *ParseError) {
	i := 0
	negative := false
	if i < len(s) && (s[i] == '+' || s[i] == '-') {
		negative = s[i] == '-'
		i++
	}
	if i >= len(s) {
		return Value{}, tokenError(pos, i-1, "expected integer digits")
	}
	if s[i] == '0' && i+1 < len(s) {
		switch s[i+1] {
		case 'x', 'o', 'b':
			if i > 0 {
				return Value{}, tokenError(pos, i, "sign is not allowed on a non-decimal integer")
			}
			base := 16
			prefix := "0x"
			switch s[i+1] {
			case 'o':
				base, prefix = 8, "0o"
			case 'b':
				base, prefix = 2, "0b"
			}
			n, end, terr := scanIntegerDigits(s, i+2, base, pos)
			if terr != nil {
				return Value{}, terr
			}
			if end != len(s) {
				return Value{}, tokenError(pos, end, "invalid digit in "+prefix+" integer")
			}
			if n > math.MaxInt64 {
				return Value{}, tokenError(pos, i, "integer out of 64-bit range")
			}
			return Value{Kind: ValueInteger, Integer: int64(n)}, nil
		case '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '_':
			return Value{}, tokenError(pos, i+1, "leading zero in decimal integer")
		}
	}
	n, end, terr := scanIntegerDigits(s, i, 10, pos)
	if terr != nil {
		return Value{}, terr
	}
	if end != len(s) {
		return Value{}, tokenError(pos, end, "invalid character in integer")
	}
	if negative {
		if n > uint64(math.MaxInt64)+1 {
			return Value{}, tokenError(pos, i, "integer out of 64-bit range")
		}
		if n == uint64(math.MaxInt64)+1 {
			return Value{Kind: ValueInteger, Integer: math.MinInt64}, nil
		}
		return Value{Kind: ValueInteger, Integer: -int64(n)}, nil
	}
	if n > math.MaxInt64 {
		return Value{}, tokenError(pos, i, "integer out of 64-bit range")
	}
	return Value{Kind: ValueInteger, Integer: int64(n)}, nil
}

func scanIntegerDigits(s []byte, start, base int, pos Position) (uint64, int, *ParseError) {
	i := start
	if i >= len(s) || digitForBase(s[i], base) < 0 {
		if i >= len(s) {
			return 0, i, tokenError(pos, i, "expected digits")
		}
		return 0, i, tokenError(pos, i, "expected digit")
	}
	n := uint64(0)
	prevDigit := false
	for i < len(s) {
		d := digitForBase(s[i], base)
		if d >= 0 {
			if n > (math.MaxUint64-uint64(d))/uint64(base) {
				return 0, i, tokenError(pos, i, "integer out of 64-bit range")
			}
			n = n*uint64(base) + uint64(d)
			prevDigit = true
			i++
			continue
		}
		if s[i] == '_' {
			if !prevDigit || i+1 >= len(s) || digitForBase(s[i+1], base) < 0 {
				return 0, i, tokenError(pos, i, "underscore must be between digits")
			}
			prevDigit = false
			i++
			continue
		}
		break
	}
	if !prevDigit {
		return 0, i, tokenError(pos, i-1, "underscore must be between digits")
	}
	return n, i, nil
}

func digitForBase(b byte, base int) int {
	v := hexValue(b)
	if v < 0 || v >= base {
		return -1
	}
	return v
}

func scanFloatDigits(s []byte, start int, pos Position) (int, *ParseError) {
	i := start
	if i >= len(s) || s[i] < '0' || s[i] > '9' {
		if i >= len(s) {
			return i, tokenError(pos, i, "expected digits")
		}
		return i, tokenError(pos, i, "expected digit")
	}
	prevDigit := false
	for i < len(s) {
		if s[i] >= '0' && s[i] <= '9' {
			prevDigit = true
			i++
			continue
		}
		if s[i] == '_' {
			if !prevDigit || i+1 >= len(s) || s[i+1] < '0' || s[i+1] > '9' {
				return i, tokenError(pos, i, "underscore must be between digits")
			}
			prevDigit = false
			i++
			continue
		}
		break
	}
	if !prevDigit {
		return i, tokenError(pos, i-1, "underscore must be between digits")
	}
	return i, nil
}

func parseFloatToken(s []byte, pos Position) (Value, *ParseError) {
	i := 0
	negative := false
	if i < len(s) && (s[i] == '+' || s[i] == '-') {
		negative = s[i] == '-'
		i++
	}
	rest := s[i:]
	switch {
	case bytes.Equal(rest, []byte("inf")):
		if negative {
			return Value{Kind: ValueFloat, Float: math.Inf(-1)}, nil
		}
		return Value{Kind: ValueFloat, Float: math.Inf(1)}, nil
	case bytes.Equal(rest, []byte("nan")):
		return Value{Kind: ValueFloat, Float: math.NaN()}, nil
	}
	intStart := i
	if i >= len(s) {
		return Value{}, tokenError(pos, i-1, "expected float digits")
	}
	if s[i] == '0' && i+1 < len(s) && (s[i+1] == '_' || s[i+1] >= '0' && s[i+1] <= '9') {
		return Value{}, tokenError(pos, i+1, "leading zero in float")
	}
	end, terr := scanFloatDigits(s, i, pos)
	if terr != nil {
		return Value{}, terr
	}
	i = end
	hasFrac := false
	hasExp := false
	if i < len(s) && s[i] == '.' {
		hasFrac = true
		i++
		end, terr = scanFloatDigits(s, i, pos)
		if terr != nil {
			return Value{}, terr
		}
		i = end
	}
	if i < len(s) && (s[i] == 'e' || s[i] == 'E') {
		hasExp = true
		i++
		if i < len(s) && (s[i] == '+' || s[i] == '-') {
			i++
		}
		end, terr = scanFloatDigits(s, i, pos)
		if terr != nil {
			return Value{}, terr
		}
		i = end
	}
	if i != len(s) {
		return Value{}, tokenError(pos, i, "invalid character in float")
	}
	if !hasFrac && !hasExp {
		return Value{}, tokenError(pos, intStart, "invalid float")
	}
	clean := bytes.ReplaceAll(s[intStart:i], []byte("_"), nil)
	if negative {
		clean = append([]byte{'-'}, clean...)
	}
	f, err := strconv.ParseFloat(string(clean), 64)
	if err != nil {
		return Value{}, tokenError(pos, intStart, "float is outside the binary64 range")
	}
	return Value{Kind: ValueFloat, Float: f}, nil
}

func parseDateTimeToken(s []byte, pos Position) (Value, *ParseError) {
	date, next, terr := parseDate(s, 0, pos)
	if terr != nil {
		return Value{}, terr
	}
	if next == len(s) {
		return Value{Kind: ValueLocalDate, Date: date}, nil
	}
	if s[next] != 'T' && s[next] != 't' && s[next] != ' ' {
		return Value{}, tokenError(pos, next, "expected T, a space, or end of date")
	}
	clock, next, terr := parseClock(s, next+1, pos)
	if terr != nil {
		return Value{}, terr
	}
	if next == len(s) {
		return Value{Kind: ValueLocalDateTime, Date: date, Time: clock}, nil
	}
	if s[next] == 'Z' || s[next] == 'z' {
		if next+1 != len(s) {
			return Value{}, tokenError(pos, next+1, "unexpected character after Z offset")
		}
		return Value{Kind: ValueOffsetDateTime, Date: date, Time: clock}, nil
	}
	if s[next] != '+' && s[next] != '-' {
		return Value{}, tokenError(pos, next, "expected date-time offset")
	}
	offset, end, terr := parseOffset(s, next, pos)
	if terr != nil {
		return Value{}, terr
	}
	if end != len(s) {
		return Value{}, tokenError(pos, end, "unexpected character after date-time offset")
	}
	return Value{
		Kind:          ValueOffsetDateTime,
		Date:          date,
		Time:          clock,
		OffsetSeconds: offset,
	}, nil
}

func parseLocalTimeToken(s []byte, pos Position) (Value, *ParseError) {
	clock, next, terr := parseClock(s, 0, pos)
	if terr != nil {
		return Value{}, terr
	}
	if next != len(s) {
		return Value{}, tokenError(pos, next, "date is required before a time offset")
	}
	return Value{Kind: ValueLocalTime, Time: clock}, nil
}

func parseDate(s []byte, start int, pos Position) (LocalDate, int, *ParseError) {
	year, next, terr := readDecimal(s, start, 4, pos, "four-digit year")
	if terr != nil {
		return LocalDate{}, 0, terr
	}
	if next >= len(s) || s[next] != '-' {
		return LocalDate{}, 0, tokenError(pos, next, "expected - in date")
	}
	month, next, terr := readDecimal(s, next+1, 2, pos, "two-digit month")
	if terr != nil {
		return LocalDate{}, 0, terr
	}
	if next >= len(s) || s[next] != '-' {
		return LocalDate{}, 0, tokenError(pos, next, "expected - in date")
	}
	day, next, terr := readDecimal(s, next+1, 2, pos, "two-digit day")
	if terr != nil {
		return LocalDate{}, 0, terr
	}
	if month < 1 || month > 12 {
		return LocalDate{}, 0, tokenError(pos, start+5, "month out of range")
	}
	if day < 1 || day > daysInMonth(year, month) {
		return LocalDate{}, 0, tokenError(pos, start+8, "day out of range")
	}
	return LocalDate{Year: year, Month: month, Day: day}, next, nil
}

func parseClock(s []byte, start int, pos Position) (LocalTime, int, *ParseError) {
	hour, next, terr := readDecimal(s, start, 2, pos, "two-digit hour")
	if terr != nil {
		return LocalTime{}, 0, terr
	}
	if next >= len(s) || s[next] != ':' {
		return LocalTime{}, 0, tokenError(pos, next, "expected : in time")
	}
	minute, next, terr := readDecimal(s, next+1, 2, pos, "two-digit minute")
	if terr != nil {
		return LocalTime{}, 0, terr
	}
	if next >= len(s) || s[next] != ':' {
		return LocalTime{}, 0, tokenError(pos, next, "expected : in time")
	}
	second, next, terr := readDecimal(s, next+1, 2, pos, "two-digit second")
	if terr != nil {
		return LocalTime{}, 0, terr
	}
	if hour > 23 {
		return LocalTime{}, 0, tokenError(pos, start, "hour out of range")
	}
	if minute > 59 {
		return LocalTime{}, 0, tokenError(pos, start+3, "minute out of range")
	}
	if second > 60 {
		return LocalTime{}, 0, tokenError(pos, start+6, "second out of range")
	}
	clock := LocalTime{Hour: hour, Minute: minute, Second: second}
	if next < len(s) && s[next] == '.' {
		fracStart := next + 1
		i := fracStart
		for i < len(s) && s[i] >= '0' && s[i] <= '9' {
			i++
		}
		if i == fracStart {
			return LocalTime{}, 0, tokenError(pos, fracStart, "expected fractional-second digits")
		}
		clock.Fraction = string(s[fracStart:i])
		nano := i - fracStart
		if nano > 9 {
			nano = 9
		}
		for j := fracStart; j < fracStart+nano; j++ {
			clock.Nanosecond = clock.Nanosecond*10 + int(s[j]-'0')
		}
		for j := nano; j < 9; j++ {
			clock.Nanosecond *= 10
		}
		next = i
	}
	return clock, next, nil
}

func readDecimal(s []byte, start, count int, pos Position, what string) (int, int, *ParseError) {
	if start+count > len(s) {
		return 0, 0, tokenError(pos, len(s), "expected "+what)
	}
	value := 0
	for i := 0; i < count; i++ {
		b := s[start+i]
		if b < '0' || b > '9' {
			return 0, 0, tokenError(pos, start+i, "expected "+what)
		}
		value = value*10 + int(b-'0')
	}
	return value, start + count, nil
}

func parseOffset(s []byte, start int, pos Position) (int, int, *ParseError) {
	sign := 1
	if s[start] == '-' {
		sign = -1
	}
	hour, next, terr := readDecimal(s, start+1, 2, pos, "two-digit offset hour")
	if terr != nil {
		return 0, 0, terr
	}
	if next >= len(s) || s[next] != ':' {
		return 0, 0, tokenError(pos, next, "expected : in offset")
	}
	minute, next, terr := readDecimal(s, next+1, 2, pos, "two-digit offset minute")
	if terr != nil {
		return 0, 0, terr
	}
	if hour > 23 {
		return 0, 0, tokenError(pos, start+1, "offset hour out of range")
	}
	if minute > 59 {
		return 0, 0, tokenError(pos, start+4, "offset minute out of range")
	}
	return sign * (hour*3600 + minute*60), next, nil
}

func daysInMonth(year, month int) int {
	switch month {
	case 2:
		if year%4 == 0 && (year%100 != 0 || year%400 == 0) {
			return 29
		}
		return 28
	case 4, 6, 9, 11:
		return 30
	default:
		return 31
	}
}
