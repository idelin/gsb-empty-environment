package paseto

import (
	"bytes"
	"crypto/subtle"
	"encoding/json"
	"io"
)

// constantTimeEqualString compares two strings without data-dependent timing.
func constantTimeEqualString(a, b string) int {
	return subtle.ConstantTimeCompare([]byte(a), []byte(b))
}

// constantTimeEqual compares two byte slices without data-dependent timing.
func constantTimeEqual(a, b []byte) int {
	return subtle.ConstantTimeCompare(a, b)
}

// jsonDecoder returns a decoder configured for hardening:
//   - UseNumber keeps numeric dates/claims exact instead of converting them
//     into lossy float64 values,
//   - DisallowUnknownFields is intentionally NOT enabled because PASETO
//     payloads carry application-specific claims,
//   - depth and trailing-data checks are applied separately below.
func jsonDecoder(data []byte) *json.Decoder {
	dec := json.NewDecoder(bytes.NewReader(data))
	dec.UseNumber()
	return dec
}

// checkJSONDepth scans raw JSON and rejects nesting deeper than MaxJSONDepth.
// It counts object/array nesting while ignoring brackets that appear inside
// strings (including escaped quotes).
func checkJSONDepth(data []byte) error {
	depth := 0
	inString := false
	escaped := false
	for _, b := range data {
		if inString {
			switch {
			case escaped:
				escaped = false
			case b == '\\':
				escaped = true
			case b == '"':
				inString = false
			}
			continue
		}
		switch b {
		case '"':
			inString = true
		case '{', '[':
			depth++
			if depth > MaxJSONDepth {
				return ErrInvalidFooter
			}
		case '}', ']':
			if depth == 0 {
				return ErrInvalidFooter
			}
			depth--
		}
	}
	if inString || depth != 0 {
		return ErrInvalidFooter
	}
	return nil
}

// decodeJSONObjectStrict parses data as a depth-limited JSON object and rejects
// trailing tokens, non-object roots, arrays or scalar footers.
func decodeJSONObjectStrict(data []byte) (map[string]any, error) {
	if len(data) > MaxFooterLength {
		return nil, ErrInvalidFooter
	}
	if err := checkJSONDepth(data); err != nil {
		return nil, err
	}
	dec := jsonDecoder(data)
	var obj map[string]any
	if err := dec.Decode(&obj); err != nil {
		return nil, ErrInvalidFooter
	}
	if obj == nil {
		return nil, ErrInvalidFooter
	}
	var extra any
	if err := dec.Decode(&extra); err != io.EOF {
		return nil, ErrInvalidFooter
	}
	return obj, nil
}

// decodeJSONClaims parses a depth-limited JSON token payload into the target
// value and rejects trailing data.
func decodeJSONClaims(data []byte, dst any) error {
	if err := checkJSONDepth(data); err != nil {
		return err
	}
	dec := jsonDecoder(data)
	if err := dec.Decode(dst); err != nil {
		return ErrMalformedToken
	}
	var extra any
	if err := dec.Decode(&extra); err != io.EOF {
		return ErrMalformedToken
	}
	return nil
}

func marshalJSON(v any) ([]byte, error) {
	data, err := json.Marshal(v)
	if err != nil {
		return nil, ErrInvalidFooter
	}
	return data, nil
}
