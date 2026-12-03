package brski

import (
	"bytes"
	"crypto/x509"
	"encoding/base64"
	"encoding/json"
	"fmt"
	"io"
	"strings"
	"time"
)

const (
	// VoucherWrapperKey is the YANG module namespace-qualified wrapper key
	// used by the RFC 8366 JSON encoding.
	VoucherWrapperKey = "ietf-voucher:voucher"

	// MinNonceLength is the minimum accepted decoded nonce size in bytes.
	MinNonceLength = 16
)

// Assertion is the RFC 8366 voucher assertion enumeration.
type Assertion string

const (
	// AssertionVerified: the manufacturer verified the device identity/ownership.
	AssertionVerified Assertion = "verified"
	// AssertionLogged: the manufacturer logged the bootstrap request.
	AssertionLogged Assertion = "logged"
	// AssertionProximity: the claim rests on physical proximity.
	AssertionProximity Assertion = "proximity"
)

// Valid reports whether a is a recognized RFC 8366 assertion value.
func (a Assertion) Valid() bool {
	switch a {
	case AssertionVerified, AssertionLogged, AssertionProximity:
		return true
	default:
		return false
	}
}

// Rank returns the assurance strength of an assertion:
// verified=3, logged=2, proximity=1. Unknown values rank 0.
func (a Assertion) Rank() int {
	switch a {
	case AssertionVerified:
		return 3
	case AssertionLogged:
		return 2
	case AssertionProximity:
		return 1
	default:
		return 0
	}
}

// AtLeast reports whether a satisfies the required minimum level.
func (a Assertion) AtLeast(minimum Assertion) bool {
	return a.Rank() >= minimum.Rank()
}

// RevocationChecks is the domain-cert-revocation-checks enumeration.
type RevocationChecks string

const (
	RevocationChecksEnabled  RevocationChecks = "enabled"
	RevocationChecksDisabled RevocationChecks = "disabled"
)

// Valid reports whether r is a recognized revocation-checks value.
func (r RevocationChecks) Valid() bool {
	switch r {
	case RevocationChecksEnabled, RevocationChecksDisabled:
		return true
	default:
		return false
	}
}

// Voucher is a parsed and schema-validated RFC 8366 voucher document.
type Voucher struct {
	// CreatedOn is the parsed created-on timestamp.
	CreatedOn time.Time
	// ExpiresOn is the parsed expires-on timestamp.
	ExpiresOn time.Time
	// HasCreatedOn records whether created-on was present.
	HasCreatedOn bool
	// HasExpiresOn records whether expires-on was present.
	HasExpiresOn bool

	// Assertion is the mandatory assertion level.
	Assertion Assertion
	// SerialNumber is the mandatory device serial-number string.
	SerialNumber string
	// IDEVIDIssuer is the decoded idevid-issuer binary: per RFC 8366 it is
	// the Pledge IDevID Authority Key Identifier value (see
	// idevidIssuerMatches for the accepted encodings).
	IDEVIDIssuer []byte

	// PinnedDomainCert is the parsed Base64 DER pinned-domain-cert anchor.
	PinnedDomainCert *x509.Certificate
	// PinnedDomainCertDER is the original decoded DER bytes.
	PinnedDomainCertDER []byte

	// DomainRevocationChecks is the optional revocation policy enum ("" if absent).
	DomainRevocationChecks RevocationChecks

	// Nonce is the decoded voucher nonce (nil when the field is absent).
	Nonce []byte

	// RawJSON is the exact document bytes passed to ParseVoucher; these are
	// the bytes covered by the outer signature callback.
	RawJSON []byte
}

// voucherAllowedFields is the strict allow-list for the voucher object.
var voucherAllowedFields = map[string]struct{}{
	"created-on":                    {},
	"expires-on":                    {},
	"assertion":                     {},
	"serial-number":                 {},
	"idevid-issuer":                 {},
	"pinned-domain-cert":            {},
	"domain-cert-revocation-checks": {},
	"nonce":                         {},
}

// ParseVoucher strictly parses an RFC 8366 JSON voucher document wrapped as
// {"ietf-voucher:voucher": {...}}. It rejects unknown fields at both object
// levels, duplicate keys, non-string leaf values and any trailing bytes.
// Field-level validation (enum values, RFC 3339 times, Base64 DER
// certificates and the 16-byte nonce minimum) is performed here as well.
func ParseVoucher(data []byte) (*Voucher, error) {
	if len(bytes.TrimSpace(data)) == 0 {
		return nil, fmt.Errorf("%w: empty document", ErrInvalidVoucher)
	}

	fields, err := decodeVoucherObject(data)
	if err != nil {
		return nil, err
	}

	voucher := &Voucher{RawJSON: append([]byte(nil), data...)}

	assertionValue, ok := fields["assertion"]
	if !ok || assertionValue == "" {
		return nil, fmt.Errorf("%w: missing mandatory field %q", ErrInvalidVoucher, "assertion")
	}
	voucher.Assertion = Assertion(assertionValue)
	if !voucher.Assertion.Valid() {
		return nil, fmt.Errorf("%w: assertion %q is not one of verified/logged/proximity",
			ErrBadAssertion, assertionValue)
	}

	serialNumber, ok := fields["serial-number"]
	if !ok || strings.TrimSpace(serialNumber) == "" {
		return nil, fmt.Errorf("%w: missing or empty mandatory field %q", ErrInvalidVoucher, "serial-number")
	}
	voucher.SerialNumber = serialNumber

	if raw, ok := fields["created-on"]; ok {
		parsed, err := parseRFC3339(raw)
		if err != nil {
			return nil, fmt.Errorf("%w: created-on %q: %v", ErrBadTimestamp, raw, err)
		}
		voucher.CreatedOn = parsed
		voucher.HasCreatedOn = true
	}

	if raw, ok := fields["expires-on"]; ok {
		parsed, err := parseRFC3339(raw)
		if err != nil {
			return nil, fmt.Errorf("%w: expires-on %q: %v", ErrBadTimestamp, raw, err)
		}
		voucher.ExpiresOn = parsed
		voucher.HasExpiresOn = true
	}

	if raw, ok := fields["domain-cert-revocation-checks"]; ok {
		checks := RevocationChecks(raw)
		if !checks.Valid() {
			return nil, fmt.Errorf("%w: domain-cert-revocation-checks %q is not enabled/disabled",
				ErrInvalidVoucher, raw)
		}
		voucher.DomainRevocationChecks = checks
	}

	if raw, ok := fields["idevid-issuer"]; ok {
		decoded, err := decodeBase64Field(raw)
		if err != nil {
			return nil, fmt.Errorf("%w: idevid-issuer: %v", ErrBadEncoding, err)
		}
		if len(decoded) == 0 {
			return nil, fmt.Errorf("%w: idevid-issuer must not be empty", ErrInvalidVoucher)
		}
		voucher.IDEVIDIssuer = decoded
	}

	rawPinned, ok := fields["pinned-domain-cert"]
	if !ok || rawPinned == "" {
		return nil, fmt.Errorf("%w: missing mandatory field %q", ErrInvalidVoucher, "pinned-domain-cert")
	}
	pinnedDER, err := decodeBase64Field(rawPinned)
	if err != nil {
		return nil, fmt.Errorf("%w: pinned-domain-cert: %v", ErrBadEncoding, err)
	}
	pinnedCert, err := x509.ParseCertificate(pinnedDER)
	if err != nil {
		return nil, fmt.Errorf("%w: pinned-domain-cert DER parse failed: %v", ErrBadCertificate, err)
	}
	voucher.PinnedDomainCert = pinnedCert
	voucher.PinnedDomainCertDER = pinnedDER

	if rawNonce, ok := fields["nonce"]; ok {
		nonce, err := decodeBase64Field(rawNonce)
		if err != nil {
			return nil, fmt.Errorf("%w: nonce: %v", ErrBadEncoding, err)
		}
		if len(nonce) < MinNonceLength {
			return nil, fmt.Errorf("%w: decoded nonce is %d bytes, want at least %d",
				ErrNonceTooShort, len(nonce), MinNonceLength)
		}
		voucher.Nonce = nonce
	}

	return voucher, nil
}

// parseRFC3339 parses an RFC 3339 date-time and rejects empty input.
func parseRFC3339(value string) (time.Time, error) {
	if strings.TrimSpace(value) == "" {
		return time.Time{}, fmt.Errorf("empty timestamp")
	}
	parsed, err := time.Parse(time.RFC3339, value)
	if err != nil {
		return time.Time{}, err
	}
	return parsed, nil
}

// decodeBase64Field decodes a YANG binary/base64x509-cert JSON string. The
// RFC 8366 JSON encoding uses standard padded Base64; whitespace is tolerated
// and a few equivalent alphabets are accepted defensively.
func decodeBase64Field(value string) ([]byte, error) {
	cleaned := strings.NewReplacer(" ", "", "\t", "", "\n", "", "\r", "").Replace(value)
	if decoded, err := base64.StdEncoding.DecodeString(cleaned); err == nil {
		return decoded, nil
	}
	if decoded, err := base64.RawStdEncoding.DecodeString(cleaned); err == nil {
		return decoded, nil
	}
	if decoded, err := base64.URLEncoding.DecodeString(cleaned); err == nil {
		return decoded, nil
	}
	if decoded, err := base64.RawURLEncoding.DecodeString(cleaned); err == nil {
		return decoded, nil
	}
	return nil, fmt.Errorf("invalid Base64")
}

// decodeVoucherObject performs the strict two-level parse: the top-level
// wrapper object containing exactly ietf-voucher:voucher, and the voucher
// object whose keys must be in voucherAllowedFields.
func decodeVoucherObject(data []byte) (map[string]string, error) {
	decoder := json.NewDecoder(bytes.NewReader(data))

	firstToken, err := decoder.Token()
	if err != nil {
		return nil, fmt.Errorf("%w: JSON decode failed: %v", ErrInvalidVoucher, err)
	}
	if delim, ok := firstToken.(json.Delim); !ok || delim != '{' {
		return nil, fmt.Errorf("%w: top-level JSON value must be an object", ErrInvalidVoucher)
	}

	wrapperPresent := false
	var voucherRaw json.RawMessage

	for decoder.More() {
		keyToken, err := decoder.Token()
		if err != nil {
			return nil, fmt.Errorf("%w: decoding wrapper key: %v", ErrInvalidVoucher, err)
		}
		key, ok := keyToken.(string)
		if !ok {
			return nil, fmt.Errorf("%w: wrapper object key must be a string", ErrInvalidVoucher)
		}
		if key != VoucherWrapperKey {
			return nil, fmt.Errorf("%w: top-level key %q is not the required %q wrapper",
				ErrUnknownField, key, VoucherWrapperKey)
		}
		if wrapperPresent {
			return nil, fmt.Errorf("%w: duplicate wrapper key %q", ErrDuplicateKey, key)
		}
		wrapperPresent = true

		if err := decoder.Decode(&voucherRaw); err != nil {
			return nil, fmt.Errorf("%w: decoding %q value: %v", ErrInvalidVoucher, VoucherWrapperKey, err)
		}
	}

	if _, err := decoder.Token(); err != nil { // consume closing '}'
		return nil, fmt.Errorf("%w: unterminated wrapper object: %v", ErrInvalidVoucher, err)
	}

	// Anything else (second JSON value, garbage bytes) is trailing data.
	if _, err := decoder.Token(); err != io.EOF {
		if err == nil {
			return nil, fmt.Errorf("%w: another JSON value follows the voucher document", ErrTrailingData)
		}
		return nil, fmt.Errorf("%w: %v", ErrTrailingData, err)
	}

	if !wrapperPresent {
		return nil, fmt.Errorf("%w: missing required wrapper key %q", ErrInvalidVoucher, VoucherWrapperKey)
	}

	return decodeVoucherFields(voucherRaw)
}

// decodeVoucherFields walks the voucher object, enforcing the allow-list,
// duplicate-key rejection and string-typed leaf values.
func decodeVoucherFields(data json.RawMessage) (map[string]string, error) {
	decoder := json.NewDecoder(bytes.NewReader(data))

	firstToken, err := decoder.Token()
	if err != nil {
		return nil, fmt.Errorf("%w: voucher object decode failed: %v", ErrInvalidVoucher, err)
	}
	if delim, ok := firstToken.(json.Delim); !ok || delim != '{' {
		return nil, fmt.Errorf("%w: %q value must be a JSON object", ErrInvalidVoucher, VoucherWrapperKey)
	}

	fields := make(map[string]string)
	for decoder.More() {
		keyToken, err := decoder.Token()
		if err != nil {
			return nil, fmt.Errorf("%w: decoding voucher field key: %v", ErrInvalidVoucher, err)
		}
		key, ok := keyToken.(string)
		if !ok {
			return nil, fmt.Errorf("%w: voucher field key must be a string", ErrInvalidVoucher)
		}
		if _, allowed := voucherAllowedFields[key]; !allowed {
			return nil, fmt.Errorf("%w: voucher field %q is not part of the RFC 8366 schema",
				ErrUnknownField, key)
		}
		if _, duplicated := fields[key]; duplicated {
			return nil, fmt.Errorf("%w: voucher field %q appears more than once", ErrDuplicateKey, key)
		}

		valueToken, err := decoder.Token()
		if err != nil {
			return nil, fmt.Errorf("%w: decoding value of field %q: %v", ErrInvalidVoucher, key, err)
		}
		value, ok := valueToken.(string)
		if !ok {
			return nil, fmt.Errorf("%w: voucher field %q must be a JSON string", ErrInvalidVoucher, key)
		}
		fields[key] = value
	}

	if _, err := decoder.Token(); err != nil { // consume closing '}'
		return nil, fmt.Errorf("%w: unterminated voucher object: %v", ErrInvalidVoucher, err)
	}
	if _, err := decoder.Token(); err != io.EOF {
		return nil, fmt.Errorf("%w: unexpected bytes inside voucher object: %v", ErrTrailingData, err)
	}

	return fields, nil
}
