package paseto

import (
	"bytes"
)

// DoS hardening limits. A legitimate v4 token/footers is far smaller.
const (
	// MaxTokenLength bounds the complete serialized token.
	MaxTokenLength = 64 * 1024
	// MaxFooterLength bounds the raw footer bytes.
	MaxFooterLength = 4 * 1024
	// MaxJSONDepth bounds JSON nesting depth inside payloads and footers.
	MaxJSONDepth = 16
)

const (
	headerPublic = "v4.public."
	headerLocal  = "v4.local."
)

// parsedToken holds the strictly validated structural pieces of a v4 token.
type parsedToken struct {
	purpose   string // "public" or "local"
	payload   []byte // decoded third segment
	footer    []byte // raw fourth segment bytes, nil when absent
	hasFooter bool
}

// parseToken enforces every structural rule before any cryptographic work:
// only 3 or 4 dot-separated segments, header exactly "v4.public." or
// "v4.local.", no empty segments, strict unpadded base64url payload, and
// bounded total/footer sizes.
func parseToken(token string) (*parsedToken, error) {
	if len(token) == 0 || len(token) > MaxTokenLength {
		return nil, ErrMalformedToken
	}

	segments := bytes.Split([]byte(token), []byte{'.'})
	if len(segments) != 3 && len(segments) != 4 {
		return nil, ErrMalformedToken
	}
	if string(segments[0]) != "v4" {
		return nil, ErrUnsupportedVersion
	}

	var header, purpose string
	switch string(segments[1]) {
	case "public":
		purpose, header = "public", headerPublic
	case "local":
		purpose, header = "local", headerLocal
	default:
		return nil, ErrUnsupportedPurpose
	}

	// Reject version/purpose confusion such as "v4.public..payload" (empty
	// payload segment) or a trailing dot that yields an empty footer.
	for _, seg := range segments {
		if len(seg) == 0 {
			return nil, ErrMalformedToken
		}
	}
	if !bytes.HasPrefix([]byte(token), []byte(header)) {
		return nil, ErrMalformedToken
	}

	payload, err := base64URLDecode(segments[2])
	if err != nil {
		return nil, err
	}

	pt := &parsedToken{purpose: purpose, payload: payload}
	if len(segments) == 4 {
		footer, err := base64URLDecode(segments[3])
		if err != nil {
			return nil, err
		}
		if len(footer) > MaxFooterLength {
			return nil, ErrInvalidFooter
		}
		pt.footer = footer
		pt.hasFooter = true
	}
	return pt, nil
}

// splitHeader is exported through the package-level helper below so callers can
// reject downgrades before attempting verification.
func splitHeader(token string) (version, purpose string, err error) {
	segments := bytes.Split([]byte(token), []byte{'.'})
	if len(segments) < 2 {
		return "", "", ErrMalformedToken
	}
	return string(segments[0]), string(segments[1]), nil
}

// InspectHeader returns the version and purpose strings of a serialized token
// without performing any cryptographic operation.
func InspectHeader(token string) (version, purpose string, err error) {
	return splitHeader(token)
}
