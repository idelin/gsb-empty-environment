package sts

import (
	"encoding/json"
	"time"
)

// NumericDate is a JSON numeric date (seconds since the Unix epoch) as used
// by JWT registered claims such as exp and nbf (RFC 7519 Section 2).
type NumericDate struct {
	Time  time.Time
	Valid bool
}

func (n NumericDate) MarshalJSON() ([]byte, error) {
	if !n.Valid {
		return []byte("null"), nil
	}
	return json.Marshal(n.Time.Unix())
}

func (n *NumericDate) UnmarshalJSON(data []byte) error {
	if string(data) == "null" {
		n.Valid = false
		return nil
	}
	var raw json.Number
	if err := json.Unmarshal(data, &raw); err != nil {
		return err
	}
	seconds, err := raw.Int64()
	if err != nil {
		return err
	}
	n.Time = time.Unix(seconds, 0).UTC()
	n.Valid = true
	return nil
}

// Audience is the JWT aud claim, which may be a single string or an array.
type Audience []string

func (a Audience) MarshalJSON() ([]byte, error) {
	switch len(a) {
	case 0:
		return []byte("null"), nil
	case 1:
		return json.Marshal(a[0])
	default:
		return json.Marshal([]string(a))
	}
}

func (a *Audience) UnmarshalJSON(data []byte) error {
	if string(data) == "null" {
		*a = nil
		return nil
	}
	var single string
	if err := json.Unmarshal(data, &single); err == nil {
		*a = Audience{single}
		return nil
	}
	var many []string
	if err := json.Unmarshal(data, &many); err != nil {
		return err
	}
	*a = Audience(many)
	return nil
}

// Contains reports whether the audience list contains value.
func (a Audience) Contains(value string) bool {
	for _, entry := range a {
		if entry == value {
			return true
		}
	}
	return false
}

// Actor is the JWT act claim (RFC 8693 Section 4.1) describing the chain of
// delegated actors. Nested actors live in the inner Actor field.
type Actor struct {
	Sub    string `json:"sub"`
	Tenant string `json:"tenant,omitempty"`
	Actor  *Actor `json:"act,omitempty"`
}

// Claims is the set of JWT claims understood and produced by the STS.
type Claims struct {
	Issuer    string      `json:"iss"`
	Subject   string      `json:"sub"`
	Audience  Audience    `json:"aud"`
	Expiry    NumericDate `json:"exp"`
	NotBefore NumericDate `json:"nbf,omitempty"`
	IssuedAt  NumericDate `json:"iat,omitempty"`
	JWTID     string      `json:"jti,omitempty"`
	Scope     string      `json:"scope,omitempty"`
	Tenant    string      `json:"tenant,omitempty"`
	Actor     *Actor      `json:"act,omitempty"`
}

// Scopes returns the space-delimited scope claim as a slice.
func (c Claims) Scopes() []string {
	return splitScopes(c.Scope)
}
