package prins

import (
	"fmt"
	"strconv"
	"strings"
	"unicode/utf8"
)

// parseJSONPointer implements RFC 6901 escaping exactly once per token. It
// rejects the whole-document pointer and empty/ambiguous tokens so that a
// policy check can never be bypassed with alternate spellings.
func parseJSONPointer(pointer string) ([]string, error) {
	if pointer == "" {
		return nil, fmt.Errorf("the whole-document pointer is not allowed")
	}
	if !strings.HasPrefix(pointer, "/") {
		return nil, fmt.Errorf("JSON Pointer must start with '/'")
	}
	if !utf8.ValidString(pointer) {
		return nil, fmt.Errorf("JSON Pointer contains invalid UTF-8")
	}

	rawTokens := strings.Split(pointer[1:], "/")
	tokens := make([]string, 0, len(rawTokens))
	for _, raw := range rawTokens {
		if raw == "" {
			return nil, fmt.Errorf("empty JSON Pointer token")
		}
		token, err := decodePointerToken(raw)
		if err != nil {
			return nil, err
		}
		if isSuspiciousPointerToken(token) {
			return nil, fmt.Errorf("path-escaping token %q is not allowed", token)
		}
		tokens = append(tokens, token)
	}
	return tokens, nil
}

func decodePointerToken(raw string) (string, error) {
	var builder strings.Builder
	builder.Grow(len(raw))
	for i := 0; i < len(raw); i++ {
		if raw[i] != '~' {
			builder.WriteByte(raw[i])
			continue
		}
		if i+1 >= len(raw) {
			return "", fmt.Errorf("trailing '~' in JSON Pointer token")
		}
		i++
		switch raw[i] {
		case '0':
			builder.WriteByte('~')
		case '1':
			builder.WriteByte('/')
		default:
			return "", fmt.Errorf("invalid JSON Pointer escape '~%c'", raw[i])
		}
	}
	token := builder.String()
	if token == "" {
		return "", fmt.Errorf("empty JSON Pointer token")
	}
	return token, nil
}

func isSuspiciousPointerToken(token string) bool {
	lower := strings.ToLower(token)
	if lower == "." || lower == ".." || strings.Contains(lower, "..") {
		return true
	}
	if strings.ContainsAny(token, "\\\x00") {
		return true
	}
	for _, character := range token {
		if character < 0x20 || character == 0x7f {
			return true
		}
	}
	// JSON Pointer itself never URL-decodes. Reject common encoded separators
	// explicitly so a downstream layer cannot reinterpret an approved-looking
	// path after this package has checked it.
	for _, encoded := range []string{"%2f", "%5c", "%2e%2e", "%00"} {
		if strings.Contains(lower, encoded) {
			return true
		}
	}
	return false
}

func encodeJSONPointer(tokens []string) string {
	var builder strings.Builder
	for _, token := range tokens {
		builder.WriteByte('/')
		builder.WriteString(strings.ReplaceAll(strings.ReplaceAll(token, "~", "~0"), "/", "~1"))
	}
	return builder.String()
}

func pathsEqual(left, right []string) bool {
	if len(left) != len(right) {
		return false
	}
	for i := range left {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

// pathsOverlap reports whether one path contains the other. Modifying either
// an ancestor or a descendant of a protected value is forbidden.
func pathsOverlap(left, right []string) bool {
	shorter := len(left)
	if len(right) < shorter {
		shorter = len(right)
	}
	for i := 0; i < shorter; i++ {
		if left[i] != right[i] {
			return false
		}
	}
	return true
}

func parseArrayIndex(token string) (int, error) {
	if token == "" {
		return 0, fmt.Errorf("empty array index")
	}
	if token == "-" {
		return 0, fmt.Errorf("'-' is only valid as an add target")
	}
	if token[0] == '+' || (len(token) > 1 && token[0] == '0') {
		return 0, fmt.Errorf("invalid array index %q", token)
	}
	index, err := strconv.ParseUint(token, 10, strconv.IntSize-1)
	if err != nil {
		return 0, fmt.Errorf("invalid array index %q", token)
	}
	return int(index), nil
}
