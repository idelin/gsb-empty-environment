package msrp

import (
	"net"
	"net/url"
	"strings"
)

// PathURI is a validated MSRP path URI (RFC 4975 section 3.2):
//
//	msrp://host[:port]/<session-id>[;tcp]
//	msrps://host[:port]/<session-id>[;tls]
//
// SessionID is the path segment that identifies the MSRP session endpoint
// and is used as part of the reassembly isolation key.
type PathURI struct {
	// Raw is the original header value.
	Raw string
	// Scheme is the lower-cased scheme: "msrp" or "msrps".
	Scheme string
	// Secure is true for msrps://.
	Secure bool
	// Host is the validated hostname or IP literal without port.
	Host string
	// Port is the explicit port, or 0 when absent.
	Port int
	// SessionID is the single path segment identifying the session.
	SessionID string
	// Transport is the optional ";tcp" / ";tls" parameter (lower-cased),
	// or "" when absent.
	Transport string
}

// String returns the canonical normalized form.
func (u *PathURI) String() string {
	var b strings.Builder
	b.WriteString(u.Scheme)
	b.WriteString("://")
	if strings.Contains(u.Host, ":") && net.ParseIP(u.Host) != nil {
		b.WriteByte('[')
		b.WriteString(u.Host)
		b.WriteByte(']')
	} else {
		b.WriteString(u.Host)
	}
	if u.Port != 0 {
		b.WriteByte(':')
		b.WriteString(itoa(u.Port))
	}
	b.WriteByte('/')
	b.WriteString(u.SessionID)
	if u.Transport != "" {
		b.WriteByte(';')
		b.WriteString(u.Transport)
	}
	return b.String()
}

func itoa(n int) string {
	if n == 0 {
		return "0"
	}
	var buf [12]byte
	i := len(buf)
	for n > 0 {
		i--
		buf[i] = byte('0' + n%10)
		n /= 10
	}
	return string(buf[i:])
}

// validSessionIDChars accepts the RFC 3986 unreserved set plus the common
// generated-id characters '+' and '='. Session ids are opaque to the relay
// but must be single, control-free path segments.
func validSessionID(s string) bool {
	if len(s) == 0 || len(s) > 128 {
		return false
	}
	for i := 0; i < len(s); i++ {
		c := s[i]
		switch {
		case c >= 'a' && c <= 'z':
		case c >= 'A' && c <= 'Z':
		case c >= '0' && c <= '9':
		case c == '-' || c == '.' || c == '_' || c == '~':
		case c == '+' || c == '=':
		default:
			return false
		}
	}
	return true
}

func validMSRPHost(host string) bool {
	if host == "" || len(host) > 253 {
		return false
	}
	if ip := net.ParseIP(host); ip != nil {
		return true
	}
	if host == "localhost" {
		return true
	}
	labels := strings.Split(host, ".")
	for _, label := range labels {
		if len(label) == 0 || len(label) > 63 {
			return false
		}
		if label[0] == '-' || label[len(label)-1] == '-' {
			return false
		}
		for i := 0; i < len(label); i++ {
			c := label[i]
			if !(c >= 'a' && c <= 'z' || c >= 'A' && c <= 'Z' || c >= '0' && c <= '9' || c == '-') {
				return false
			}
		}
	}
	return true
}

// ParsePathURI strictly validates an MSRP path URI and extracts the session
// identifier. It returns a *Violation with CodeBadPathURI on any problem.
func ParsePathURI(raw string) (*PathURI, error) {
	s := strings.TrimSpace(raw)
	if s == "" {
		return nil, newViolation(CodeBadPathURI, "", "empty path URI")
	}
	lower := strings.ToLower(s)
	var scheme string
	var secure bool
	switch {
	case strings.HasPrefix(lower, "msrps://"):
		scheme, secure = "msrps", true
	case strings.HasPrefix(lower, "msrp://"):
		scheme, secure = "msrp", false
	default:
		return nil, newViolation(CodeBadPathURI, "",
			"path URI must use msrp:// or msrps:// scheme: %q", raw)
	}

	u, err := url.Parse(s)
	if err != nil {
		return nil, newViolation(CodeBadPathURI, "", "invalid URI %q: %v", raw, err)
	}
	if u.Scheme == "" || !strings.EqualFold(u.Scheme, scheme) || u.Opaque != "" {
		return nil, newViolation(CodeBadPathURI, "", "not a hierarchical %s URI: %q", scheme, raw)
	}
	if u.User != nil {
		return nil, newViolation(CodeBadPathURI, "", "userinfo is not allowed in MSRP path URI: %q", raw)
	}
	host := u.Hostname()
	if !validMSRPHost(host) {
		return nil, newViolation(CodeBadPathURI, "", "invalid host in path URI %q", raw)
	}
	port := 0
	if portStr := u.Port(); portStr != "" {
		n, perr := parseDecimalSmall(portStr)
		if perr != nil || n < 1 || n > 65535 {
			return nil, newViolation(CodeBadPathURI, "", "invalid port %q in path URI %q", portStr, raw)
		}
		port = int(n)
	}
	if u.Path == "" || u.Path[0] != '/' || len(u.Path) == 1 {
		return nil, newViolation(CodeBadPathURI, "", "path URI missing session identifier: %q", raw)
	}
	segment := u.Path[1:]
	// The session id is the first path segment; an optional ";tcp|;tls"
	// transport parameter follows it.
	var sessionID, transport string
	if semi := strings.IndexByte(segment, ';'); semi >= 0 {
		sessionID = segment[:semi]
		transport = strings.ToLower(segment[semi+1:])
		if transport != "tcp" && transport != "tls" {
			return nil, newViolation(CodeBadPathURI, "",
				"unsupported transport parameter %q in path URI %q (want ;tcp or ;tls)", transport, raw)
		}
	} else {
		sessionID = segment
	}
	if !validSessionID(sessionID) {
		return nil, newViolation(CodeBadPathURI, "",
			"invalid session identifier %q in path URI %q", sessionID, raw)
	}
	if strings.ContainsAny(sessionID, "/?#") {
		return nil, newViolation(CodeBadPathURI, "", "session identifier must be a single path segment: %q", raw)
	}
	return &PathURI{
		Raw:       s,
		Scheme:    scheme,
		Secure:    secure,
		Host:      host,
		Port:      port,
		SessionID: sessionID,
		Transport: transport,
	}, nil
}

// MustParsePathURI is a test/helper convenience that panics on invalid URIs.
func MustParsePathURI(raw string) *PathURI {
	u, err := ParsePathURI(raw)
	if err != nil {
		panic(err)
	}
	return u
}
