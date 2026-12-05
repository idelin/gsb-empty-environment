package stirshaken

import (
	"bytes"
	"encoding/json"
	"fmt"
	"io"
	"sort"
	"strconv"
	"strings"
)

// rejectDuplicateKeys performs a token walk over a JSON document and fails if
// any object contains two members with the same key. encoding/json silently
// keeps the last value, which is an ambiguity attack surface for PASSporT
// claims (e.g. two "iat" or "orig" members).
func rejectDuplicateKeys(data []byte) error {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()

	type frame struct {
		isObject bool
		keys     map[string]struct{}
		awaitKey bool // only meaningful for object frames
	}
	var stack []*frame

	finishValue := func() {
		if n := len(stack); n > 0 && stack[n-1].isObject {
			stack[n-1].awaitKey = true
		}
	}

	for {
		tok, err := dec.Token()
		if err == io.EOF {
			return nil
		}
		if err != nil {
			return fmt.Errorf("%w: JSON token error: %v", ErrBadClaims, err)
		}

		switch t := tok.(type) {
		case json.Delim:
			switch t {
			case '{':
				stack = append(stack, &frame{isObject: true, keys: map[string]struct{}{}, awaitKey: true})
			case '[':
				stack = append(stack, &frame{isObject: false})
			case '}':
				if len(stack) == 0 || !stack[len(stack)-1].isObject {
					return fmt.Errorf("%w: unmatched '}'", ErrBadClaims)
				}
				stack = stack[:len(stack)-1]
				finishValue()
			case ']':
				if len(stack) == 0 || stack[len(stack)-1].isObject {
					return fmt.Errorf("%w: unmatched ']'", ErrBadClaims)
				}
				stack = stack[:len(stack)-1]
				finishValue()
			}
		case string:
			if n := len(stack); n > 0 && stack[n-1].isObject && stack[n-1].awaitKey {
				f := stack[n-1]
				if _, dup := f.keys[t]; dup {
					return fmt.Errorf("%w: duplicate JSON object key %q", ErrBadClaims, t)
				}
				f.keys[t] = struct{}{}
				f.awaitKey = false
			} else {
				// String value.
				finishValue()
			}
		default:
			// json.Number, bool or nil: scalar value.
			finishValue()
		}
	}
}

// decodeStrictJSONObject unmarshals data into dst while rejecting duplicate
// keys, unknown struct fields and trailing data.
func decodeStrictJSONObject(data []byte, dst any) error {
	trimmed := bytes.TrimSpace(data)
	if len(trimmed) == 0 || trimmed[0] != '{' {
		return fmt.Errorf("%w: expected a JSON object", ErrBadClaims)
	}
	if err := rejectDuplicateKeys(trimmed); err != nil {
		return err
	}
	dec := json.NewDecoder(bytes.NewReader(trimmed))
	dec.DisallowUnknownFields()
	if err := dec.Decode(dst); err != nil {
		return fmt.Errorf("%w: %v", ErrBadClaims, err)
	}
	if dec.More() {
		return fmt.Errorf("%w: trailing data after JSON object", ErrBadClaims)
	}
	return nil
}

// strictIntegerToken validates that a raw JSON number token is an integer
// literal with no fraction, exponent or leading-zero gimmick. This rejects
// values such as 1.4326954e9, 1443208345.0 or "1443208345" (string).
func strictIntegerToken(raw json.RawMessage) (int64, error) {
	token := strings.TrimSpace(string(raw))
	if token == "" {
		return 0, fmt.Errorf("%w: missing integer", ErrBadClaims)
	}
	if !isStrictIntegerLiteral(token) {
		return 0, fmt.Errorf("%w: iat must be a plain integer timestamp, got %q", ErrBadClaims, token)
	}
	v, err := strconv.ParseInt(token, 10, 64)
	if err != nil {
		return 0, fmt.Errorf("%w: iat out of int64 range: %v", ErrBadClaims, err)
	}
	return v, nil
}

func isStrictIntegerLiteral(s string) bool {
	if s == "" {
		return false
	}
	i := 0
	if s[0] == '-' {
		i = 1
		if len(s) == 1 {
			return false
		}
	}
	digits := s[i:]
	if digits == "" {
		return false
	}
	if len(digits) > 1 && digits[0] == '0' {
		return false // JSON does not allow leading zeros
	}
	for _, r := range digits {
		if r < '0' || r > '9' {
			return false
		}
	}
	return true
}

// CanonicalJSON returns the deterministic JSON serialization required by
// RFC 8225 Section 9 (and used by the SHAKEN claim ordering in RFC 8588):
// object member names sorted lexicographically at every level, no insignificant
// whitespace, and numbers preserved as their literal tokens.
//
// The input is first round-tripped through encoding/json so structs and maps
// are accepted; the re-encoding itself performs the canonical key sorting.
func CanonicalJSON(v any) ([]byte, error) {
	raw, err := json.Marshal(v)
	if err != nil {
		return nil, fmt.Errorf("stirshaken: canonical json marshal: %w", err)
	}
	var decoded any
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	if err := dec.Decode(&decoded); err != nil {
		return nil, fmt.Errorf("stirshaken: canonical json decode: %w", err)
	}
	var buf bytes.Buffer
	if err := writeCanonical(&buf, decoded); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

// CanonicalJSONBytes re-canonicalizes an existing JSON document.
func CanonicalJSONBytes(raw []byte) ([]byte, error) {
	var decoded any
	dec := json.NewDecoder(bytes.NewReader(raw))
	dec.UseNumber()
	if err := dec.Decode(&decoded); err != nil {
		return nil, fmt.Errorf("stirshaken: canonical json decode: %w", err)
	}
	var buf bytes.Buffer
	if err := writeCanonical(&buf, decoded); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

func writeCanonical(buf *bytes.Buffer, v any) error {
	switch t := v.(type) {
	case nil:
		buf.WriteString("null")
	case bool:
		if t {
			buf.WriteString("true")
		} else {
			buf.WriteString("false")
		}
	case string:
		b, err := json.Marshal(t)
		if err != nil {
			return err
		}
		buf.Write(b)
	case json.Number:
		buf.WriteString(t.String())
	case float64:
		buf.WriteString(strconv.FormatFloat(t, 'g', -1, 64))
	case []any:
		buf.WriteByte('[')
		for i, elem := range t {
			if i > 0 {
				buf.WriteByte(',')
			}
			if err := writeCanonical(buf, elem); err != nil {
				return err
			}
		}
		buf.WriteByte(']')
	case map[string]any:
		keys := make([]string, 0, len(t))
		for k := range t {
			keys = append(keys, k)
		}
		sort.Strings(keys)
		buf.WriteByte('{')
		for i, k := range keys {
			if i > 0 {
				buf.WriteByte(',')
			}
			kb, err := json.Marshal(k)
			if err != nil {
				return err
			}
			buf.Write(kb)
			buf.WriteByte(':')
			if err := writeCanonical(buf, t[k]); err != nil {
				return err
			}
		}
		buf.WriteByte('}')
	default:
		return fmt.Errorf("stirshaken: unsupported canonical JSON value type %T", v)
	}
	return nil
}

// base64URLDecode decodes unpadded (or padded) base64url as used by JWS.
func base64URLDecode(s string) ([]byte, error) {
	if b, err := base64RawURLDecode(s); err == nil {
		return b, nil
	}
	return base64PaddedURLDecode(s)
}

// base64URLEncode emits unpadded base64url (RFC 7515 encoding).
func base64URLEncode(b []byte) string {
	return base64RawURLEncode(b)
}
