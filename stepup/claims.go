package stepup

import (
	"bytes"
	"encoding/json"
	"fmt"
	"math"
	"strconv"
	"strings"
)

// Claims is the verified authentication context extracted from a presented
// credential after its signature and issuer have been validated by an
// upstream component.
type Claims struct {
	// Subject is the OIDC/OAuth "sub" claim identifying the end user/session.
	Subject string `json:"sub"`
	// ACR is the Authentication Context Class Reference ("acr" claim).
	ACR string `json:"acr"`
	// AMR is the Authentication Methods References ("amr" claim).
	AMR []string `json:"amr"`
	// AuthTime is the "auth_time" claim as Unix seconds.
	AuthTime int64 `json:"auth_time"`
}

// Validate performs defensive value checks that complement signature
// verification. Negative auth_time is rejected here; overflow is rejected by
// ParseAuthTime/ParseClaimsJSON while decoding.
func (c Claims) Validate() error {
	if c.AuthTime < 0 {
		return violation(ReasonAuthTimeInvalid, ErrAuthTimeInvalid,
			fmt.Sprintf("auth_time=%d is negative", c.AuthTime))
	}
	return nil
}

// ParseClaimsJSON decodes a verified JWT payload or OAuth introspection JSON
// document into Claims. The decoder uses json.Number so that an auth_time
// value exceeding int64 range is rejected instead of being silently truncated
// or wrapped.
func ParseClaimsJSON(data []byte) (Claims, error) {
	decoder := json.NewDecoder(bytes.NewReader(data))
	decoder.UseNumber()
	var raw map[string]any
	if err := decoder.Decode(&raw); err != nil {
		return Claims{}, fmt.Errorf("stepup: decode claims JSON: %w", err)
	}
	return ClaimsFromMap(raw)
}

// ClaimsFromMap builds Claims from a decoded claim map (for example a JWT
// payload decoded with encoding/json into map[string]any or an introspection
// response).
func ClaimsFromMap(raw map[string]any) (Claims, error) {
	var claims Claims

	if value, ok := raw["sub"]; ok && value != nil {
		text, ok := value.(string)
		if !ok {
			return Claims{}, fmt.Errorf("stepup: claim %q must be a string", "sub")
		}
		claims.Subject = text
	}
	if value, ok := raw["acr"]; ok && value != nil {
		text, ok := value.(string)
		if !ok {
			return Claims{}, fmt.Errorf("stepup: claim %q must be a string", "acr")
		}
		claims.ACR = text
	}
	if value, ok := raw["amr"]; ok && value != nil {
		amr, err := parseAMR(value)
		if err != nil {
			return Claims{}, err
		}
		claims.AMR = amr
	}
	if value, ok := raw["auth_time"]; ok && value != nil {
		authTime, err := ParseAuthTime(value)
		if err != nil {
			return Claims{}, err
		}
		claims.AuthTime = authTime
	}
	return claims, nil
}

func parseAMR(value any) ([]string, error) {
	switch typed := value.(type) {
	case []any:
		amr := make([]string, 0, len(typed))
		for i, item := range typed {
			text, ok := item.(string)
			if !ok {
				return nil, fmt.Errorf("stepup: amr[%d] must be a string", i)
			}
			amr = append(amr, text)
		}
		return amr, nil
	case []string:
		return append([]string(nil), typed...), nil
	case string:
		// Some issuers emit amr as a single string rather than an array.
		return []string{typed}, nil
	default:
		return nil, fmt.Errorf("stepup: amr must be an array of strings")
	}
}

// ParseAuthTime decodes an auth_time claim expressed as Unix seconds. It
// accepts int64/int, float64/float32 (the default encoding/json numbers),
// json.Number and numeric strings. Negative values and values outside the
// int64 range are rejected to block negative or overflow auth_time tampering.
func ParseAuthTime(value any) (int64, error) {
	switch typed := value.(type) {
	case int64:
		if typed < 0 {
			return 0, fmt.Errorf("%w: %d", ErrAuthTimeInvalid, typed)
		}
		return typed, nil
	case int:
		if typed < 0 {
			return 0, fmt.Errorf("%w: %d", ErrAuthTimeInvalid, typed)
		}
		return int64(typed), nil
	case json.Number:
		if parsed, err := typed.Int64(); err == nil {
			if parsed < 0 {
				return 0, fmt.Errorf("%w: %s", ErrAuthTimeInvalid, typed.String())
			}
			return parsed, nil
		}
		floatValue, err := typed.Float64()
		if err != nil {
			return 0, fmt.Errorf("%w: %q", ErrAuthTimeInvalid, typed.String())
		}
		return authTimeFromFloat(floatValue)
	case float64:
		return authTimeFromFloat(typed)
	case float32:
		return authTimeFromFloat(float64(typed))
	case string:
		text := strings.TrimSpace(typed)
		if parsed, err := strconv.ParseInt(text, 10, 64); err == nil {
			if parsed < 0 {
				return 0, fmt.Errorf("%w: %q", ErrAuthTimeInvalid, text)
			}
			return parsed, nil
		}
		floatValue, err := strconv.ParseFloat(text, 64)
		if err != nil {
			return 0, fmt.Errorf("%w: %q", ErrAuthTimeInvalid, text)
		}
		return authTimeFromFloat(floatValue)
	default:
		return 0, fmt.Errorf("%w: unsupported claim type %T", ErrAuthTimeInvalid, value)
	}
}

func authTimeFromFloat(value float64) (int64, error) {
	if math.IsNaN(value) || math.IsInf(value, 0) {
		return 0, fmt.Errorf("%w: non-finite value", ErrAuthTimeInvalid)
	}
	if value < 0 {
		return 0, fmt.Errorf("%w: %v", ErrAuthTimeInvalid, value)
	}
	if value != math.Trunc(value) {
		return 0, fmt.Errorf("%w: fractional seconds are not supported", ErrAuthTimeInvalid)
	}
	// Compare against the rounded float representation of MaxInt64; anything
	// at or above it cannot be represented safely as a Unix-seconds int64.
	if value >= float64(math.MaxInt64) {
		return 0, fmt.Errorf("%w: %v exceeds int64 range", ErrAuthTimeInvalid, value)
	}
	return int64(value), nil
}
