package httpsig

import (
	"bufio"
	"errors"
	"fmt"
	"net/http"
	"net/textproto"
	"net/url"
	"sort"
	"strconv"
	"strings"
)

// Message is the gateway-facing abstraction of the HTTP message being
// signed or verified. It covers both requests (Method/Scheme/Authority/
// RequestTarget/Path/Query/Header) and responses (Status/Header).
//
// Header uses the standard http.Header representation. Lookup for covered
// fields is case-insensitive, so mixed-case wire names are accepted.
type Message struct {
	// Method is the HTTP method, e.g. "POST" (@method).
	Method string
	// Scheme is "http" or "https" (@scheme).
	Scheme string
	// Authority is the host[:port] authority (@authority).
	Authority string
	// RequestTarget is the raw origin-form request target, e.g.
	// "/v1/pay?tenant=acme" (@request-target).
	RequestTarget string
	// Path optionally overrides the raw path component (@path). When empty
	// it is derived from RequestTarget.
	Path string
	// Query optionally overrides the raw query string without its leading
	// "?" (@query). When empty it is derived from RequestTarget.
	Query string
	// Status is the response status code (@status); zero for requests.
	Status int
	// Header holds the message fields in wire order per key.
	Header http.Header
	// Request optionally references the associated request when verifying
	// a response signature that covers request components with the
	// ";req" parameter.
	Request *Message
}

// NewRequestMessage adapts a server-side *http.Request into a Message.
// The scheme is derived from the URL, the TLS state and finally the
// X-Forwarded-Proto header (the gateway may override Scheme afterwards).
func NewRequestMessage(r *http.Request) *Message {
	if r == nil {
		return &Message{}
	}
	msg := &Message{
		Method: r.Method,
		Header: r.Header,
	}
	if r.URL != nil {
		msg.Scheme = r.URL.Scheme
		msg.RequestTarget = r.URL.RequestURI()
		msg.Authority = r.URL.Host
	}
	if msg.RequestTarget == "" {
		msg.RequestTarget = r.RequestURI
	}
	if msg.Authority == "" {
		msg.Authority = r.Host
	}
	if msg.Scheme == "" {
		switch {
		case r.TLS != nil:
			msg.Scheme = "https"
		default:
			if xfp := strings.TrimSpace(r.Header.Get("X-Forwarded-Proto")); xfp != "" {
				msg.Scheme = strings.TrimSpace(strings.Split(xfp, ",")[0])
			} else {
				msg.Scheme = "http"
			}
		}
	}
	if msg.Method == "" {
		msg.Method = "GET"
	}
	return msg
}

// ParseHeaderBlock parses a raw HTTP header block (without the request
// line) into an http.Header. It accepts mixed-case field names, repeated
// field lines and RFC 9110 obs-fold continuation lines (a line beginning
// with SP or HTAB is folded into the previous field value with a single
// space). It is intended for gateway hosts that retain the raw header
// block instead of the parsed net/http representation.
func ParseHeaderBlock(block string) (http.Header, error) {
	headers := http.Header{}
	scanner := bufio.NewScanner(strings.NewReader(block))
	scanner.Buffer(make([]byte, 0, 64*1024), 1024*1024)
	lastCanonical := ""
	lineNo := 0
	for scanner.Scan() {
		lineNo++
		line := strings.TrimSuffix(scanner.Text(), "\r")
		if line == "" {
			continue
		}
		if line[0] == ' ' || line[0] == '\t' {
			if lastCanonical == "" {
				return nil, fmt.Errorf("httpsig: folded header line %d has no preceding field", lineNo)
			}
			cont := strings.TrimSpace(line)
			values := headers[lastCanonical]
			values[len(values)-1] = strings.TrimSpace(values[len(values)-1] + " " + cont)
			continue
		}
		colon := strings.IndexByte(line, ':')
		if colon < 0 {
			return nil, fmt.Errorf("httpsig: malformed header line %d: %q", lineNo, line)
		}
		name := strings.TrimSpace(line[:colon])
		value := strings.TrimSpace(line[colon+1:])
		if name == "" {
			return nil, fmt.Errorf("httpsig: empty header name on line %d", lineNo)
		}
		canonical := textproto.CanonicalMIMEHeaderKey(name)
		headers.Add(canonical, value)
		lastCanonical = canonical
	}
	if err := scanner.Err(); err != nil {
		return nil, fmt.Errorf("httpsig: reading header block: %w", err)
	}
	return headers, nil
}

// splitRequestTarget splits an origin-form request target into the raw
// path and the raw query (without the leading '?').
func splitRequestTarget(target string) (path, query string) {
	if idx := strings.IndexByte(target, '?'); idx >= 0 {
		return splitPathAuthority(target[:idx]), target[idx+1:]
	}
	return splitPathAuthority(target), ""
}

// splitPathAuthority removes an absolute-form scheme://authority prefix,
// preserving the raw (still percent-encoded) path.
func splitPathAuthority(pathPart string) string {
	for _, prefix := range []string{"https://", "http://"} {
		if rest, ok := strings.CutPrefix(pathPart, prefix); ok {
			if idx := strings.IndexByte(rest, '/'); idx >= 0 {
				return rest[idx:]
			}
			return ""
		}
	}
	return pathPart
}

func (m *Message) pathComponent() string {
	if m.Path != "" {
		return m.Path
	}
	path, _ := splitRequestTarget(m.RequestTarget)
	return path
}

func (m *Message) queryComponent() string {
	if m.Query != "" {
		return m.Query
	}
	_, query := splitRequestTarget(m.RequestTarget)
	return query
}

func (m *Message) targetURIFallback() string {
	target := m.RequestTarget
	if strings.HasPrefix(target, "http://") || strings.HasPrefix(target, "https://") {
		return target // absolute-form request target
	}
	authority := m.Authority
	if authority == "" {
		authority = headerComponentValue(m.Header, "Host")
	}
	scheme := m.Scheme
	if scheme == "" {
		scheme = "http"
	}
	if target == "" {
		target = m.Path
		if m.Query != "" {
			target += "?" + m.Query
		}
	}
	return scheme + "://" + authority + target
}

// headerComponentValue implements the RFC 9421 field component value rule
// used by this component: the field name is matched case-insensitively,
// every wire value is trimmed of leading/trailing whitespace and multiple
// values (repeated field lines) are concatenated in wire order with a
// single comma and space separator. The combined result is trimmed once
// more so the component value never carries outer whitespace.
func headerComponentValue(headers http.Header, name string) string {
	if headers == nil {
		return ""
	}
	wanted := strings.ToLower(name)
	var keys []string
	for key := range headers {
		if strings.ToLower(key) == wanted {
			keys = append(keys, key)
		}
	}
	sort.Strings(keys)
	var parts []string
	for _, key := range keys {
		for _, value := range headers[key] {
			parts = append(parts, strings.TrimSpace(value))
		}
	}
	return strings.TrimSpace(strings.Join(parts, ", "))
}

// queryParamOccurrences parses the raw query string as
// application/x-www-form-urlencoded (HTML URL section 5.1 style: '&'
// separators, '=' assignment, percent-encoding and '+' as space) and
// returns the decoded value of the named parameter together with the
// number of occurrences. Per RFC 9421 section 2.2.8 a name occurring
// more than once must not be used as a @query-param component.
func queryParamOccurrences(query, name string) (value string, occurrences int, err error) {
	for _, pair := range strings.Split(query, "&") {
		if pair == "" {
			continue
		}
		rawKey, rawValue, hasEquals := strings.Cut(pair, "=")
		key, err := url.QueryUnescape(rawKey)
		if err != nil {
			return "", 0, fmt.Errorf("invalid percent-encoding in query parameter name: %w", err)
		}
		if key != name {
			continue
		}
		occurrences++
		if !hasEquals {
			value = ""
			continue
		}
		decoded, err := url.QueryUnescape(rawValue)
		if err != nil {
			return "", 0, fmt.Errorf("invalid percent-encoding in query parameter %q: %w", name, err)
		}
		value = decoded
	}
	return value, occurrences, nil
}

// ComponentValue resolves one covered component identifier against the
// message and returns the exact component value that participates in the
// signature base.
//
// name is the component identifier string (for example "@method" or
// "x-tenant"); params are the identifier's Structured Fields parameters
// (notably "name" for "@query-param" and the Boolean "req" selector).
func ComponentValue(name string, params []SFParam, msg *Message) (string, error) {
	if msg == nil {
		return "", errors.New("httpsig: nil message")
	}
	component := strings.ToLower(name)
	target := msg
	if useRequest, ok := ParamBool(params, "req"); ok && useRequest && msg.Request != nil {
		target = msg.Request
	}

	switch component {
	case "@method":
		return target.Method, nil
	case "@authority":
		if target.Authority != "" {
			return target.Authority, nil
		}
		return headerComponentValue(target.Header, "host"), nil
	case "@scheme":
		return target.Scheme, nil
	case "@target-uri":
		if target.RequestTarget != "" || target.Authority != "" || target.Scheme != "" {
			return target.targetURIFallback(), nil
		}
		return "", nil
	case "@request-target":
		if target.RequestTarget != "" {
			return target.RequestTarget, nil
		}
		if target.Path != "" {
			if target.Query != "" {
				return target.Path + "?" + target.Query, nil
			}
			return target.Path, nil
		}
		return "", nil
	case "@path":
		return target.pathComponent(), nil
	case "@query":
		return target.queryComponent(), nil
	case "@query-param":
		paramName, ok := ParamString(params, "name")
		if !ok || paramName == "" {
			return "", fmt.Errorf("%w: @query-param requires a string \"name\" parameter", ErrComponent)
		}
		query := target.queryComponent()
		value, occurrences, err := queryParamOccurrences(query, paramName)
		if err != nil {
			return "", fmt.Errorf("%w: %v", ErrComponent, err)
		}
		switch {
		case occurrences == 0:
			return "", fmt.Errorf("%w: @query-param;name=%q does not occur in query", ErrComponent, paramName)
		case occurrences > 1:
			return "", fmt.Errorf("%w: @query-param;name=%q occurs %d times; RFC 9421 forbids signing duplicate query parameters", ErrComponent, paramName, occurrences)
		default:
			return value, nil
		}
	case "@status":
		if target.Status <= 0 {
			return "", fmt.Errorf("%w: @status requires a response status code on the message", ErrComponent)
		}
		return strconv.Itoa(target.Status), nil
	default:
		if strings.HasPrefix(component, "@") {
			return "", fmt.Errorf("%w: unknown derived component %q", ErrComponent, name)
		}
		return headerComponentValue(target.Header, component), nil
	}
}
