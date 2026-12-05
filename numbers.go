package stirshaken

import (
	"errors"
	"fmt"
	"strings"
	"unicode"
)

// MaxE164Digits is the maximum number of digits in an E.164 telephone number
// (RFC 8226 TelephoneNumber SIZE (1..15)).
const MaxE164Digits = 15

// ErrInvalidNumber is returned when a telephone number cannot be normalized to
// a pure digit string of 1..15 digits.
var ErrInvalidNumber = errors.New("stirshaken: invalid E.164 telephone number")

// visualSeparators are the formatting characters stripped during RFC 8224
// style normalization (spaces, dashes, dots and parentheses).
var visualSeparators = map[rune]bool{
	' ': true, '\t': true, '\n': true, '\r': true,
	'-': true, '.': true, '(': true, ')': true,
}

// NormalizeNumber canonicalizes a telephone number to the form used inside
// PASSporT tn claims and TNAuthList entries: a pure decimal digit string
// without a leading "+" or visual separators, with length 1..15.
//
// A single leading '+' (the E.164 international prefix marker) is removed.
// Any other non-digit character (letters, '*', '#', '/', ...) is rejected so
// that visually ambiguous values cannot bypass equality checks.
func NormalizeNumber(raw string) (string, error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return "", fmt.Errorf("%w: empty number", ErrInvalidNumber)
	}

	var digits strings.Builder
	digits.Grow(len(s))
	for i, r := range s {
		switch {
		case r >= '0' && r <= '9':
			digits.WriteRune(r)
		case i == 0 && r == '+':
			// Leading international prefix marker only.
		case visualSeparators[r]:
			// Strip visual formatting.
		default:
			return "", fmt.Errorf("%w: unexpected character %q in %q", ErrInvalidNumber, r, raw)
		}
	}

	out := digits.String()
	if len(out) < 1 || len(out) > MaxE164Digits {
		return "", fmt.Errorf("%w: digit length %d outside 1..%d for %q", ErrInvalidNumber, len(out), MaxE164Digits, raw)
	}
	return out, nil
}

// ExtractSIPNumber extracts and normalizes the telephone number carried in a
// raw SIP From/To header field value. It accepts both "<sip:...>" and bare
// URI forms as well as "tel:" URIs and display names:
//
//	"Alice" <sip:+1-415-555-0100@example.com>;tag=abc
//	<tel:+14155550100;phone-context=example.com>
//	sip:14155550100@example.com;user=phone
func ExtractSIPNumber(headerValue string) (string, error) {
	uri, err := ExtractSIPURI(headerValue)
	if err != nil {
		return "", err
	}
	user := uri.User
	if user == "" {
		return "", fmt.Errorf("%w: SIP URI %q has no user part", ErrInvalidNumber, uri.Raw)
	}
	return NormalizeNumber(user)
}

// SIPURI is the small subset of a SIP/TEL URI needed for number extraction.
type SIPURI struct {
	Scheme string // lower-case "sip", "sips" or "tel"
	User   string // user-info / telephone subscriber part (raw, may contain '+')
	Host   string // host part (for sip/sips)
	Raw    string // the URI substring that was parsed
}

// ExtractSIPURI pulls the URI out of a raw From/To header value and splits
// scheme, user and host. Display names and angle brackets are handled.
func ExtractSIPURI(headerValue string) (*SIPURI, error) {
	raw := strings.TrimSpace(headerValue)
	if raw == "" {
		return nil, fmt.Errorf("%w: empty SIP header value", ErrInvalidNumber)
	}

	// Prefer the URI enclosed in angle brackets when present.
	if open := strings.IndexByte(raw, '<'); open >= 0 {
		close := strings.IndexByte(raw[open+1:], '>')
		if close < 0 {
			return nil, fmt.Errorf("%w: unterminated angle-bracket URI in %q", ErrInvalidNumber, headerValue)
		}
		raw = strings.TrimSpace(raw[open+1 : open+1+close])
	} else {
		// No brackets: a display name could precede the URI. A SIP URI starts
		// with a known scheme; locate it rather than trusting the whole value.
		if idx := findSchemeStart(raw); idx > 0 {
			raw = strings.TrimSpace(raw[idx:])
		}
	}

	schemeLower := ""
	rest := raw
	if idx := strings.IndexByte(raw, ':'); idx > 0 {
		scheme := strings.ToLower(raw[:idx])
		switch scheme {
		case "sip", "sips", "tel":
			schemeLower = scheme
			rest = raw[idx+1:]
		}
	}
	if schemeLower == "" {
		return nil, fmt.Errorf("%w: no sip/sips/tel URI scheme in %q", ErrInvalidNumber, headerValue)
	}

	uri := &SIPURI{Scheme: schemeLower, Raw: raw}

	// Strip URI parameters (";...") and headers ("?...") that follow the
	// user/host portion. For tel URIs the subscriber is everything before the
	// first ';' or '?'.
	if i := strings.IndexAny(rest, ";?"); i >= 0 {
		rest = rest[:i]
	}

	if schemeLower == "tel" {
		uri.User = strings.TrimSpace(rest)
		return uri, nil
	}

	// sip/sips: userinfo@host. The user part may itself contain '+' and
	// visual separators.
	if at := strings.LastIndexByte(rest, '@'); at >= 0 {
		uri.User = strings.TrimSpace(rest[:at])
		uri.Host = strings.TrimSpace(rest[at+1:])
	} else {
		// "sip:14155550100" without an explicit host: treat the whole
		// remaining token as the user/subscriber.
		uri.User = strings.TrimSpace(rest)
	}
	// SIP user-info may carry percent-encoding; telephone numbers here are
	// restricted to digits/separators so no unescaping is required for the
	// supported grammar. Reject control/whitespace inside the user.
	for _, r := range uri.User {
		if unicode.IsControl(r) {
			return nil, fmt.Errorf("%w: control character in SIP user", ErrInvalidNumber)
		}
	}
	return uri, nil
}

// findSchemeStart returns the byte offset of the first sip:/sips:/tel: scheme
// occurrence (case-insensitive), or -1.
func findSchemeStart(s string) int {
	lower := strings.ToLower(s)
	best := -1
	for _, scheme := range []string{"sips:", "sip:", "tel:"} {
		if i := strings.Index(lower, scheme); i >= 0 && (best < 0 || i < best) {
			best = i
		}
	}
	return best
}

// normalizeAll normalizes every raw number, returning a deduplicated set while
// preserving order in the returned slice.
func normalizeAll(raws []string) ([]string, error) {
	out := make([]string, 0, len(raws))
	seen := make(map[string]bool, len(raws))
	for _, raw := range raws {
		n, err := NormalizeNumber(raw)
		if err != nil {
			return nil, err
		}
		if !seen[n] {
			seen[n] = true
			out = append(out, n)
		}
	}
	return out, nil
}
