package kdl

import (
	"fmt"
	"strings"
)

func keywordValue(word string, pos, end Position) (Value, bool) {
	switch word {
	case "#true":
		return Value{Kind: ValueBool, Text: "true", Raw: word, Bool: true, Position: pos, End: end}, true
	case "#false":
		return Value{Kind: ValueBool, Text: "false", Raw: word, Bool: false, Position: pos, End: end}, true
	case "#null":
		return Value{Kind: ValueNull, Text: "null", Raw: word, Position: pos, End: end}, true
	case "#nan":
		return Value{Kind: ValueNumber, Text: "nan", Raw: word, Position: pos, End: end}, true
	case "#inf":
		return Value{Kind: ValueNumber, Text: "inf", Raw: word, Position: pos, End: end}, true
	case "#-inf":
		return Value{Kind: ValueNumber, Text: "-inf", Raw: word, Position: pos, End: end}, true
	default:
		return Value{}, false
	}
}

// classifyEntryWord interprets a complete bare token in a value position.
// Bare words are KDL 2 string values unless they are numeric or #keyword.
func classifyEntryWord(word string, pos, end Position) (Value, error) {
	if value, ok := keywordValue(word, pos, end); ok {
		return value, nil
	}
	if strings.HasPrefix(word, "#") {
		return Value{}, newParseError(pos, "invalid-keyword",
			fmt.Sprintf("invalid KDL keyword %q; expected #true, #false, #null, #nan, #inf, or #-inf", word))
	}
	if looksNumericStart(word) {
		if err := validateNumberLiteral(word); err != nil {
			return Value{}, newParseError(pos, "invalid-number", err.Error())
		}
		return Value{Kind: ValueNumber, Text: word, Raw: word, Position: pos, End: end}, nil
	}
	return Value{Kind: ValueString, Text: word, Raw: word, Bare: true, Position: pos, End: end}, nil
}

func looksNumericStart(word string) bool {
	if word == "" {
		return false
	}
	switch word[0] {
	case '0', '1', '2', '3', '4', '5', '6', '7', '8', '9', '.', '+', '-':
		return true
	default:
		return false
	}
}

func validateNumberLiteral(s string) error {
	i := 0
	if i < len(s) && (s[i] == '+' || s[i] == '-') {
		i++
	}
	if i >= len(s) {
		return fmt.Errorf("empty number")
	}
	if s[i] == '0' && i+1 < len(s) {
		switch s[i+1] {
		case 'x', 'X':
			return validateRadixDigits(s, i+2, 16)
		case 'o', 'O':
			return validateRadixDigits(s, i+2, 8)
		case 'b', 'B':
			return validateRadixDigits(s, i+2, 2)
		}
	}

	digits := 0
	underscore := false
	for i < len(s) {
		c := s[i]
		if c >= '0' && c <= '9' {
			digits++
			underscore = false
			i++
			continue
		}
		if c == '_' {
			if digits == 0 || underscore {
				return fmt.Errorf("invalid underscore in number %q", s)
			}
			underscore = true
			i++
			continue
		}
		if c == '.' {
			i++
			if i >= len(s) || s[i] < '0' || s[i] > '9' {
				return fmt.Errorf("number fraction requires digits in %q", s)
			}
			digits = 0
			underscore = false
			continue
		}
		if c == 'e' || c == 'E' {
			i++
			if i < len(s) && (s[i] == '+' || s[i] == '-') {
				i++
			}
			expDigits := 0
			for i < len(s) {
				if s[i] >= '0' && s[i] <= '9' {
					expDigits++
					i++
					continue
				}
				if s[i] == '_' && expDigits > 0 {
					i++
					continue
				}
				return fmt.Errorf("invalid exponent in number %q", s)
			}
			if expDigits == 0 {
				return fmt.Errorf("exponent requires digits in number %q", s)
			}
			return nil
		}
		return fmt.Errorf("unexpected byte %q in number %q", string(c), s)
	}
	if digits == 0 {
		return fmt.Errorf("number requires digits in %q", s)
	}
	if underscore {
		return fmt.Errorf("number ends with underscore in %q", s)
	}
	return nil
}

func validateRadixDigits(s string, start, base int) error {
	if start >= len(s) {
		return fmt.Errorf("radix number requires digits in %q", s)
	}
	count := 0
	lastUnderscore := false
	for i := start; i < len(s); i++ {
		c := s[i]
		digit := -1
		switch {
		case c >= '0' && c <= '9':
			digit = int(c - '0')
		case c >= 'a' && c <= 'f':
			digit = int(c-'a') + 10
		case c >= 'A' && c <= 'F':
			digit = int(c-'A') + 10
		}
		if digit >= 0 && digit < base {
			count++
			lastUnderscore = false
			continue
		}
		if c == '_' && count > 0 && !lastUnderscore {
			lastUnderscore = true
			continue
		}
		return fmt.Errorf("invalid radix-%d number %q", base, s)
	}
	if count == 0 || lastUnderscore {
		return fmt.Errorf("invalid radix-%d number %q", base, s)
	}
	return nil
}
