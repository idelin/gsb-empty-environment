package stirshaken

import (
	"encoding/json"
	"fmt"
	"net/url"
	"strings"
)

// Required JWS Protected Header / parameter values for SHAKEN PASSporTs.
const (
	RequiredAlg    = "ES256"
	RequiredTyp    = "passport"
	RequiredPPT    = "shaken"
	IdentityHeader = "Identity"
)

// JWSHeader is the RFC 7515 JWS Protected Header subset used by STIR/SHAKEN.
// Unknown header members (kid, x5c, jku, ...) are tolerated but duplicate
// members are rejected during parsing.
type JWSHeader struct {
	Alg string `json:"alg"`
	Typ string `json:"typ"`
	Ppt string `json:"ppt"`
	X5U string `json:"x5u"`
}

// Identity is a parsed SIP Identity header value.
type Identity struct {
	// Raw is the original header value.
	Raw string
	// JWSToken is the compact JWS / detached signature portion before ';'.
	JWSToken string

	// HeaderB64 is the raw base64url Protected Header segment.
	HeaderB64 string
	// PayloadB64 is the raw base64url payload segment; empty for Compact Form.
	PayloadB64 string
	// SignatureB64 is the raw base64url signature segment.
	SignatureB64 string

	// Compact is true for the task's Compact Form "<headerB64>..<sigB64>"
	// where the payload segment is empty and must be reconstructed from the
	// SIP message.
	Compact bool
	// FullyCompact is true for the RFC 8225 Section 7 form "..<sig>" where
	// both header and payload segments are empty.
	FullyCompact bool

	// Header is the decoded Protected Header.
	Header *JWSHeader
	// HeaderJSON is the exact decoded Protected Header bytes.
	HeaderJSON []byte
	// Payload is the decoded full-form payload (nil for compact forms).
	Payload []byte
	// Signature is the decoded signature bytes (64 bytes for ES256).
	Signature []byte

	// InfoURI is the info parameter URI with SIP angle brackets removed.
	InfoURI string
	// InfoURL is the parsed info URI.
	InfoURL *url.URL
	// AlgParam is the Identity alg parameter.
	AlgParam string
	// PptParam is the Identity ppt parameter.
	PptParam string
	// Params holds all parsed semicolon parameters (keys lower-cased).
	Params map[string]string
}

// ParseIdentityHeaderField parses a full SIP header line such as
// "Identity: eyJ...;info=<...>;alg=ES256;ppt=shaken". The "Identity:" prefix
// is optional.
func ParseIdentityHeaderField(headerLine string) (*Identity, error) {
	s := strings.TrimSpace(headerLine)
	if i := strings.IndexByte(s, ':'); i > 0 {
		name := strings.ToLower(strings.TrimSpace(s[:i]))
		if name == strings.ToLower(IdentityHeader) {
			s = strings.TrimSpace(s[i+1:])
		}
	}
	return ParseIdentityHeader(s)
}

// ParseIdentityHeader parses the value of an Identity header field.
func ParseIdentityHeader(value string) (*Identity, error) {
	raw := unfoldHeaderValue(value)
	if raw == "" {
		return nil, fmt.Errorf("%w: empty Identity value", ErrMalformedIdentity)
	}

	id := &Identity{Raw: raw, Params: map[string]string{}}

	// The JWS compact token alphabet (base64url + '.') never contains ';', so
	// the first semicolon separates the digest from the SIP parameters.
	tokenPart := raw
	paramPart := ""
	if i := strings.IndexByte(raw, ';'); i >= 0 {
		tokenPart = strings.TrimSpace(raw[:i])
		paramPart = raw[i+1:]
	}
	if tokenPart == "" {
		return nil, fmt.Errorf("%w: missing JWS digest", ErrMalformedIdentity)
	}
	id.JWSToken = tokenPart

	if err := parseIdentityParams(id, paramPart); err != nil {
		return nil, err
	}

	segments := strings.Split(tokenPart, ".")
	if len(segments) != 3 {
		return nil, fmt.Errorf("%w: JWS compact form must have exactly 3 segments, got %d", ErrMalformedIdentity, len(segments))
	}
	id.HeaderB64 = segments[0]
	id.PayloadB64 = segments[1]
	id.SignatureB64 = segments[2]

	if id.SignatureB64 == "" {
		return nil, fmt.Errorf("%w: empty JWS signature segment", ErrMalformedIdentity)
	}
	if id.HeaderB64 == "" {
		if id.PayloadB64 != "" {
			return nil, fmt.Errorf("%w: empty JWS protected header segment", ErrMalformedIdentity)
		}
		// RFC 8225 Section 7 fully compact form: "..<signature>".
		id.FullyCompact = true
		id.Compact = true
	} else if id.PayloadB64 == "" {
		// Task Compact Form / RFC 7515 detached payload: "<header>..<sig>".
		id.Compact = true
	}

	if !id.FullyCompact {
		headerJSON, err := base64URLDecode(id.HeaderB64)
		if err != nil {
			return nil, fmt.Errorf("%w: protected header base64url: %v", ErrMalformedIdentity, err)
		}
		if err := rejectDuplicateKeys(headerJSON); err != nil {
			return nil, err
		}
		var hdr JWSHeader
		if err := json.Unmarshal(headerJSON, &hdr); err != nil {
			return nil, fmt.Errorf("%w: protected header JSON: %v", ErrMalformedIdentity, err)
		}
		id.HeaderJSON = headerJSON
		id.Header = &hdr
	}

	if !id.Compact {
		payload, err := base64URLDecode(id.PayloadB64)
		if err != nil {
			return nil, fmt.Errorf("%w: payload base64url: %v", ErrMalformedIdentity, err)
		}
		id.Payload = payload
	}

	sig, err := base64URLDecode(id.SignatureB64)
	if err != nil {
		return nil, fmt.Errorf("%w: signature base64url: %v", ErrMalformedIdentity, err)
	}
	id.Signature = sig

	if err := id.ValidateProtectedHeader(); err != nil {
		return nil, err
	}
	return id, nil
}

// unfoldHeaderValue removes SIP/HTTP header line folding: a CRLF (or LF)
// followed by optional linear whitespace is a continuation and carries no
// semantic characters. The JWS alphabet and parameter syntax contain no
// whitespace inside tokens, so folding can be removed safely.
func unfoldHeaderValue(s string) string {
	s = strings.ReplaceAll(s, "\r\n", "\n")
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		if s[i] == '\n' {
			j := i + 1
			for j < len(s) && (s[j] == ' ' || s[j] == '\t') {
				j++
			}
			if j > i+1 {
				i = j - 1 // skip the folded line break and its OWS
				continue
			}
		}
		b.WriteByte(s[i])
	}
	return strings.TrimSpace(b.String())
}

func parseIdentityParams(id *Identity, paramPart string) error {
	if strings.TrimSpace(paramPart) == "" {
		return fmt.Errorf("%w: missing identity parameters (info/alg/ppt)", ErrMalformedIdentity)
	}
	for _, part := range strings.Split(paramPart, ";") {
		part = strings.TrimSpace(part)
		if part == "" {
			continue
		}
		eq := strings.IndexByte(part, '=')
		if eq <= 0 {
			return fmt.Errorf("%w: malformed parameter %q", ErrMalformedIdentity, part)
		}
		key := strings.ToLower(strings.TrimSpace(part[:eq]))
		val := strings.TrimSpace(part[eq+1:])
		if _, dup := id.Params[key]; dup {
			return fmt.Errorf("%w: duplicate Identity parameter %q", ErrMalformedIdentity, key)
		}
		id.Params[key] = val
		switch key {
		case "info":
			info := stripURIQuoting(val)
			if info == "" {
				return fmt.Errorf("%w: empty info parameter", ErrMalformedIdentity)
			}
			u, err := url.Parse(info)
			if err != nil {
				return fmt.Errorf("%w: info URI %q: %v", ErrMalformedIdentity, info, err)
			}
			if !strings.EqualFold(u.Scheme, "https") {
				return fmt.Errorf("%w: info URI must use https, got scheme %q", ErrMalformedIdentity, u.Scheme)
			}
			if u.Host == "" {
				return fmt.Errorf("%w: info URI %q has no host", ErrMalformedIdentity, info)
			}
			id.InfoURI = info
			id.InfoURL = u
		case "alg":
			id.AlgParam = val
		case "ppt":
			id.PptParam = val
		}
	}
	if id.InfoURI == "" {
		return fmt.Errorf("%w: required info parameter missing", ErrMalformedIdentity)
	}
	if id.AlgParam == "" {
		return fmt.Errorf("%w: required alg parameter missing", ErrMalformedIdentity)
	}
	if id.PptParam == "" {
		return fmt.Errorf("%w: required ppt parameter missing", ErrMalformedIdentity)
	}
	return nil
}

// stripURIQuoting removes the SIP angle brackets (and optional surrounding
// double quotes) that RFC 8224 allows around the info URI.
func stripURIQuoting(v string) string {
	v = strings.TrimSpace(v)
	if len(v) >= 2 && v[0] == '<' && v[len(v)-1] == '>' {
		v = strings.TrimSpace(v[1 : len(v)-1])
	}
	if len(v) >= 2 && v[0] == '"' && v[len(v)-1] == '"' {
		v = v[1 : len(v)-1]
	}
	return strings.TrimSpace(v)
}

// ValidateProtectedHeader enforces the STIR/SHAKEN JWS header contract and
// cross-checks it against the SIP Identity parameters.
func (id *Identity) ValidateProtectedHeader() error {
	// Parameter-level algorithm/type checks first (these are present even in
	// the fully-compact form whose header is reconstructed later).
	if id.AlgParam != RequiredAlg {
		return fmt.Errorf("%w: Identity alg parameter must be %q, got %q", ErrUnsupportedAlg, RequiredAlg, id.AlgParam)
	}
	if id.PptParam != RequiredPPT {
		return fmt.Errorf("%w: Identity ppt parameter must be %q, got %q", ErrHeaderMismatch, RequiredPPT, id.PptParam)
	}

	if id.FullyCompact {
		// Header is reconstructed by the verifier from the validated
		// parameters; nothing transmitted to compare here.
		return nil
	}

	h := id.Header
	if h == nil {
		return fmt.Errorf("%w: protected header missing", ErrMalformedIdentity)
	}
	if h.Alg != RequiredAlg {
		// Explicitly covers "none", "HS256", "RS256", ... and missing alg.
		return fmt.Errorf("%w: protected header alg=%q (only %s is accepted; none/HS256 and other downgrades are rejected)", ErrUnsupportedAlg, h.Alg, RequiredAlg)
	}
	if h.Typ != RequiredTyp {
		return fmt.Errorf("%w: protected header typ must be %q, got %q", ErrHeaderMismatch, RequiredTyp, h.Typ)
	}
	if h.Ppt != RequiredPPT {
		return fmt.Errorf("%w: protected header ppt must be %q, got %q", ErrHeaderMismatch, RequiredPPT, h.Ppt)
	}
	if h.Alg != id.AlgParam {
		return fmt.Errorf("%w: alg parameter %q != protected header alg %q", ErrHeaderMismatch, id.AlgParam, h.Alg)
	}
	if h.Ppt != id.PptParam {
		return fmt.Errorf("%w: ppt parameter %q != protected header ppt %q", ErrHeaderMismatch, id.PptParam, h.Ppt)
	}
	if h.X5U == "" {
		return fmt.Errorf("%w: protected header x5u is required", ErrHeaderMismatch)
	}
	if h.X5U != id.InfoURI {
		return fmt.Errorf("%w: x5u %q does not exactly match info parameter %q", ErrHeaderMismatch, h.X5U, id.InfoURI)
	}
	return nil
}

// CheckInfoDomain verifies that the info/x5u URI host is in the trusted HTTPS
// domain allowlist. Entries are exact host names; an entry "example.com" also
// trusts sub-domains, and "*.example.com" matches one or more labels below.
func (id *Identity) CheckInfoDomain(allowedHosts []string) error {
	if id.InfoURL == nil {
		return fmt.Errorf("%w: info URI not parsed", ErrInfoDomainUntrusted)
	}
	host := strings.ToLower(strings.TrimSuffix(id.InfoURL.Hostname(), "."))
	for _, allowed := range allowedHosts {
		a := strings.ToLower(strings.TrimSpace(strings.TrimSuffix(allowed, ".")))
		if a == "" {
			continue
		}
		if strings.HasPrefix(a, "*.") {
			suffix := a[1:] // ".example.com"
			if host != "" && strings.HasSuffix(host, suffix) && len(host) > len(suffix) {
				return nil
			}
			continue
		}
		if host == a || strings.HasSuffix(host, "."+a) {
			return nil
		}
	}
	return fmt.Errorf("%w: info host %q is not in allowlist %v", ErrInfoDomainUntrusted, host, allowedHosts)
}

// SigningInput returns the JWS signing input (ASCII
// BASE64URL(ProtectedHeader) || '.' || BASE64URL(Payload)) for the payload
// bytes that were actually verified/reconstructed.
func (id *Identity) SigningInput(payloadB64 string) []byte {
	var b strings.Builder
	b.WriteString(id.HeaderB64)
	b.WriteByte('.')
	b.WriteString(payloadB64)
	return []byte(b.String())
}
