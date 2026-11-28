package paseto

import (
	"bytes"
	"encoding/json"
	"errors"
	"strconv"
	"time"
)

// NumericDate is a PASETO/JWT NumericDate: seconds since the Unix epoch, with
// optional fractional seconds. It is parsed exactly from a JSON number and
// never from a string or boolean.
type NumericDate struct {
	time.Time
}

func (n *NumericDate) UnmarshalJSON(data []byte) error {
	if len(data) == 0 || data[0] == '"' {
		return ErrClaimValidation
	}
	num, err := json.Number(data).Float64()
	if err != nil {
		return ErrClaimValidation
	}
	sec := int64(num)
	nsec := int64((num - float64(sec)) * 1e9)
	n.Time = time.Unix(sec, nsec).UTC()
	return nil
}

func (n NumericDate) MarshalJSON() ([]byte, error) {
	return []byte(json.Number(formatUnix(n.Time)).String()), nil
}

func formatUnix(t time.Time) string {
	t = t.UTC()
	if t.Nanosecond() == 0 {
		return strconv.FormatInt(t.Unix(), 10)
	}
	return strconv.FormatFloat(float64(t.Unix())+float64(t.Nanosecond())/1e9, 'f', -1, 64)
}

// Audience is the optional "aud" claim, which may be either a single string
// or an array of strings per RFC 7519.
type Audience struct {
	values []string
}

func (a *Audience) UnmarshalJSON(data []byte) error {
	trimmed := bytes.TrimSpace(data)
	if len(trimmed) == 0 {
		return ErrClaimValidation
	}
	if trimmed[0] == '[' {
		var arr []string
		if err := json.Unmarshal(trimmed, &arr); err != nil {
			return ErrClaimValidation
		}
		if len(arr) == 0 {
			return ErrClaimValidation
		}
		a.values = arr
		return nil
	}
	var single string
	if err := json.Unmarshal(trimmed, &single); err != nil {
		return ErrClaimValidation
	}
	a.values = []string{single}
	return nil
}

func (a Audience) MarshalJSON() ([]byte, error) {
	if len(a.values) == 1 {
		return json.Marshal(a.values[0])
	}
	return json.Marshal(a.values)
}

// Contains reports whether expected is one of the audience values.
func (a Audience) Contains(expected string) bool {
	for _, value := range a.values {
		if constantTimeEqualString(value, expected) == 1 {
			return true
		}
	}
	return false
}

// RegisteredClaims holds the PASETO/JWT registered claims that this package
// validates. Pointer fields are optional; a nil pointer means the claim is
// absent and is therefore not checked.
type RegisteredClaims struct {
	Issuer     string       `json:"iss,omitempty"`
	Subject    string       `json:"sub,omitempty"`
	Audience   *Audience    `json:"aud,omitempty"`
	Expiration *NumericDate `json:"exp,omitempty"`
	NotBefore  *NumericDate `json:"nbf,omitempty"`
	IssuedAt   *NumericDate `json:"iat,omitempty"`
	TokenID    string       `json:"jti,omitempty"`
}

// Claims combines registered claims with arbitrary application claims.
type Claims struct {
	RegisteredClaims
	// Extra preserves application-specific top-level claims.
	Extra map[string]any `json:"-"`
}

// UnmarshalJSON populates registered fields and retains all other top-level
// claims in Extra. Numeric values remain json.Number for exact handling.
func (c *Claims) UnmarshalJSON(data []byte) error {
	type registeredAlias RegisteredClaims
	var reg registeredAlias
	if err := json.Unmarshal(data, &reg); err != nil {
		return ErrClaimValidation
	}
	c.RegisteredClaims = RegisteredClaims(reg)

	var raw map[string]any
	dec := jsonDecoder(data)
	if err := dec.Decode(&raw); err != nil {
		return ErrClaimValidation
	}
	delete(raw, "iss")
	delete(raw, "sub")
	delete(raw, "aud")
	delete(raw, "exp")
	delete(raw, "nbf")
	delete(raw, "iat")
	delete(raw, "jti")
	if len(raw) > 0 {
		c.Extra = raw
	}
	return nil
}

// MarshalJSON emits registered fields merged with Extra claims.
func (c Claims) MarshalJSON() ([]byte, error) {
	type registeredAlias RegisteredClaims
	base, err := json.Marshal(registeredAlias(c.RegisteredClaims))
	if err != nil {
		return nil, err
	}
	if len(c.Extra) == 0 {
		return base, nil
	}
	var obj map[string]any
	if err := json.Unmarshal(base, &obj); err != nil {
		return nil, err
	}
	for k, v := range c.Extra {
		if _, exists := obj[k]; !exists {
			obj[k] = v
		}
	}
	return json.Marshal(obj)
}

// ExpectedClaims binds a token to its intended security context. Every
// non-empty field must match; implicit assertion bytes are always checked.
type ExpectedClaims struct {
	Issuer   string
	Audience string
	Subject  string
	TokenID  string
	// Leeway tolerates clock skew for exp/nbf/iat comparisons.
	Leeway time.Duration
	// Now overrides the current time; production callers leave it zero.
	Now time.Time
}

// Validate enforces all present registered claims plus the expected bindings.
// Failures wrap ErrClaimValidation so callers can detect them with errors.Is.
func (c *Claims) Validate(expected ExpectedClaims) error {
	now := expected.Now
	if now.IsZero() {
		now = time.Now()
	}
	now = now.UTC()
	leeway := expected.Leeway

	if expected.Issuer != "" {
		if c.Issuer == "" || constantTimeEqualString(c.Issuer, expected.Issuer) != 1 {
			return errors.Join(ErrClaimValidation, errors.New("issuer mismatch"))
		}
	}
	if expected.Audience != "" {
		if c.Audience == nil || !c.Audience.Contains(expected.Audience) {
			return errors.Join(ErrClaimValidation, errors.New("audience mismatch"))
		}
	}
	if expected.Subject != "" {
		if c.Subject == "" || constantTimeEqualString(c.Subject, expected.Subject) != 1 {
			return errors.Join(ErrClaimValidation, errors.New("subject mismatch"))
		}
	}
	if expected.TokenID != "" {
		if c.TokenID == "" || constantTimeEqualString(c.TokenID, expected.TokenID) != 1 {
			return errors.Join(ErrClaimValidation, errors.New("token id mismatch"))
		}
	}

	if c.Expiration != nil && now.After(c.Expiration.Add(leeway)) {
		return errors.Join(ErrClaimValidation, errors.New("token expired"))
	}
	if c.NotBefore != nil && now.Add(leeway).Before(c.NotBefore.Time) {
		return errors.Join(ErrClaimValidation, errors.New("token not yet valid"))
	}
	if c.IssuedAt != nil && now.Add(leeway).Before(c.IssuedAt.Time) {
		return errors.Join(ErrClaimValidation, errors.New("token issued in the future"))
	}
	return nil
}
