package stirshaken

import (
	"encoding/json"
	"fmt"
	"regexp"
	"time"
)

// Attestation levels defined by the SHAKEN framework (RFC 8588 / ATIS).
const (
	AttestFull    = "A" // Full Attestation: the provider verified the number owns the call.
	AttestPartial = "B" // Partial Attestation: known customer, number not fully verified.
	AttestGateway = "C" // Gateway Attestation: call passed through an untrusted gateway.
)

var uuidPattern = regexp.MustCompile(`^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$`)

// Claims is the decoded PASSporT payload (RFC 8225 + SHAKEN attest claim).
type Claims struct {
	// Attest is the SHAKEN attestation level, one of "A", "B", "C".
	Attest string `json:"attest"`
	// Orig is the originating identity; TN is the normalized orig.tn.
	Orig OrigClaim `json:"orig"`
	// Dest is the destination identity set; TN is the normalized dest.tn array.
	Dest DestClaim `json:"dest"`
	// Iat is the issued-at UNIX timestamp (integer seconds).
	Iat int64 `json:"iat"`
	// OrigID is the RFC 4122 UUID correlating this PASSporT.
	OrigID string `json:"origid"`

	// Compact is true when the claims were reconstructed from SIP headers for
	// an omitted-payload (Compact/Detached) Identity form. Such claims carry
	// only the SIP-bound orig/dest/iat fields.
	Compact bool `json:"-"`
}

// OrigClaim is the PASSporT "orig" object.
type OrigClaim struct {
	TN string `json:"tn"`
}

// DestClaim is the PASSporT "dest" object. In RFC 8225 dest.tn is an array
// because a PASSporT may assert multiple destination identities.
type DestClaim struct {
	TN []string `json:"tn"`
}

// claimsWire mirrors the strict on-the-wire shape. iat and the nested
// identity objects are raw messages so their token grammar and nesting can be
// validated explicitly.
type claimsWire struct {
	Attest string          `json:"attest"`
	Orig   json.RawMessage `json:"orig"`
	Dest   json.RawMessage `json:"dest"`
	Iat    json.RawMessage `json:"iat"`
	OrigID string          `json:"origid"`
}

type tnObjectWire struct {
	TN string `json:"tn"`
}

type tnArrayWire struct {
	TN []string `json:"tn"`
}

// DecodeClaims performs the strict full-form PASSporT claims validation:
// duplicate keys and unknown/nested fields are rejected, iat must be a plain
// integer literal, attest must be A/B/C and origid must be a canonical UUID.
func DecodeClaims(payload []byte) (*Claims, error) {
	c, err := parseClaimsPayload(payload)
	if err != nil {
		return nil, err
	}
	if !ValidAttestation(c.Attest) {
		return nil, fmt.Errorf("%w: attest must be one of A/B/C, got %q", ErrBadClaims, c.Attest)
	}
	if !ValidUUID(c.OrigID) {
		return nil, fmt.Errorf("%w: origid must be a canonical RFC 4122 UUID, got %q", ErrBadClaims, c.OrigID)
	}
	return c, nil
}

// DecodeCompactClaims decodes the SIP-reconstructed compact binding payload,
// which contains only orig/dest/iat (RFC 8224 compact reconstruction).
func DecodeCompactClaims(payload []byte) (*Claims, error) {
	c, err := parseClaimsPayload(payload)
	if err != nil {
		return nil, err
	}
	c.Compact = true
	return c, nil
}

func parseClaimsPayload(payload []byte) (*Claims, error) {
	var wire claimsWire
	if err := decodeStrictJSONObject(payload, &wire); err != nil {
		return nil, err
	}

	iat, err := strictIntegerToken(wire.Iat)
	if err != nil {
		return nil, err
	}

	var orig tnObjectWire
	if err := decodeStrictJSONObject(wire.Orig, &orig); err != nil {
		return nil, fmt.Errorf("%w: orig object invalid: %v", ErrBadClaims, err)
	}
	if orig.TN == "" {
		return nil, fmt.Errorf("%w: orig.tn is required", ErrBadClaims)
	}

	var dest tnArrayWire
	if err := decodeStrictJSONObject(wire.Dest, &dest); err != nil {
		return nil, fmt.Errorf("%w: dest object invalid: %v", ErrBadClaims, err)
	}
	if len(dest.TN) == 0 {
		return nil, fmt.Errorf("%w: dest.tn must be a non-empty array", ErrBadClaims)
	}
	for i, tn := range dest.TN {
		if tn == "" {
			return nil, fmt.Errorf("%w: dest.tn[%d] is empty", ErrBadClaims, i)
		}
	}

	return &Claims{
		Attest: wire.Attest,
		Orig:   OrigClaim{TN: orig.TN},
		Dest:   DestClaim{TN: dest.TN},
		Iat:    iat,
		OrigID: wire.OrigID,
	}, nil
}

// ValidAttestation reports whether level is a supported SHAKEN attest value.
func ValidAttestation(level string) bool {
	return level == AttestFull || level == AttestPartial || level == AttestGateway
}

// ValidUUID reports whether s is a canonical 8-4-4-4-12 hexadecimal UUID.
func ValidUUID(s string) bool {
	return uuidPattern.MatchString(s)
}

// NormalizeClaims returns a copy of c with all telephone numbers converted to
// canonical E.164 digit form and dest.tn de-duplicated.
func NormalizeClaims(c *Claims) (*Claims, error) {
	if c == nil {
		return nil, fmt.Errorf("%w: nil claims", ErrBadClaims)
	}
	origTN, err := NormalizeNumber(c.Orig.TN)
	if err != nil {
		return nil, fmt.Errorf("%w: orig.tn: %v", ErrBadClaims, err)
	}
	destTNs, err := normalizeAll(c.Dest.TN)
	if err != nil {
		return nil, fmt.Errorf("%w: dest.tn: %v", ErrBadClaims, err)
	}
	out := *c
	out.Orig = OrigClaim{TN: origTN}
	out.Dest = DestClaim{TN: destTNs}
	return &out, nil
}

// CanonicalClaimsJSON serializes claims using the RFC 8225 Section 9
// deterministic form (lexicographic keys, no whitespace).
func CanonicalClaimsJSON(c *Claims) ([]byte, error) {
	return CanonicalJSON(c)
}

// sipDateLayouts covers the HTTP-date/RFC 1123 forms used by SIP Date
// headers (RFC 3261 references RFC 2616 HTTP-date).
var sipDateLayouts = []string{
	time.RFC1123,  // Mon, 02 Jan 2006 15:04:05 MST
	time.RFC1123Z, // Mon, 02 Jan 2006 15:04:05 -0700
	"Mon, 02 Jan 2006 15:04:05 GMT",
	"Mon, 2 Jan 2006 15:04:05 MST",
	"02 Jan 2006 15:04:05 GMT",
	time.RFC3339,
}

// ParseSIPDate parses a SIP Date header value. The SIP Date header carries an
// HTTP-date in GMT; a handful of equivalent layouts are accepted for
// interoperability.
func ParseSIPDate(value string) (time.Time, error) {
	s := trimSpace(value)
	if s == "" {
		return time.Time{}, fmt.Errorf("stirshaken: empty SIP Date header")
	}
	var lastErr error
	for _, layout := range sipDateLayouts {
		t, err := time.Parse(layout, s)
		if err == nil {
			return t.UTC(), nil
		}
		lastErr = err
	}
	return time.Time{}, fmt.Errorf("stirshaken: unparseable SIP Date %q: %v", value, lastErr)
}

// ReconstructCompactPayload rebuilds the canonical, deterministic PASSporT
// JSON payload for the task's Compact Form (the JWS segment is
// "<headerB64>..<signatureB64>", payload omitted). Per the RFC 8224 compact
// reconstruction example the payload is derived from the SIP From/To/Date
// headers and serialized with RFC 8225 Section 9 key ordering:
//
//	{"dest":{"tn":["<to-e164>"]},"iat":<date-unix>,"orig":{"tn":"<from-e164>"}}
//
// The returned bytes are exactly the payload bytes whose base64url encoding is
// the JWS signing-input payload segment; the signer must sign those same bytes.
func ReconstructCompactPayload(fromHeader, toHeader, dateHeader string) ([]byte, error) {
	origTN, err := ExtractSIPNumber(fromHeader)
	if err != nil {
		return nil, fmt.Errorf("compact reconstruction From: %w", err)
	}
	destTN, err := ExtractSIPNumber(toHeader)
	if err != nil {
		return nil, fmt.Errorf("compact reconstruction To: %w", err)
	}
	date, err := ParseSIPDate(dateHeader)
	if err != nil {
		return nil, err
	}
	payload := map[string]any{
		"orig": map[string]any{"tn": origTN},
		"dest": map[string]any{"tn": []string{destTN}},
		"iat":  date.Unix(),
	}
	return CanonicalJSON(payload)
}

func trimSpace(s string) string {
	for len(s) > 0 && (s[0] == ' ' || s[0] == '\t' || s[0] == '\r' || s[0] == '\n') {
		s = s[1:]
	}
	for len(s) > 0 && (s[len(s)-1] == ' ' || s[len(s)-1] == '\t' || s[len(s)-1] == '\r' || s[len(s)-1] == '\n') {
		s = s[:len(s)-1]
	}
	return s
}
