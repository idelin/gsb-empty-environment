package mailauth

import (
	"bytes"
	"fmt"
	"strings"
)

// HeaderField preserves an RFC 5322 header field exactly as it appeared in the
// wire message. Raw includes the terminating CRLF; continuation CRLFs are left
// untouched. Value is unfolded and trimmed for semantic inspection.
type HeaderField struct {
	Index    int    `json:"index"`
	Name     string `json:"name"`
	RawName  string `json:"raw_name"`
	Value    string `json:"value"`
	RawValue string `json:"raw_value"`
	Raw      []byte `json:"-"`
	rawStart int
}

// Message is the lossless result of splitting an RFC 5322 wire message along
// the header/body boundary. Body starts immediately after the empty CRLF line.
type Message struct {
	Raw       []byte        `json:"-"`
	HeaderRaw []byte        `json:"-"`
	Body      []byte        `json:"-"`
	Headers   []HeaderField `json:"headers"`
}

// ParseError reports a structural problem in the original bytes.
type ParseError struct {
	Offset  int
	Code    string
	Message string
}

func (e *ParseError) Error() string {
	return fmt.Sprintf("%s at byte %d: %s", e.Code, e.Offset, e.Message)
}

// ParseMessage parses a raw message without rewriting bytes. Header lines MUST
// use CRLF; this is deliberate, because accepting bare LF creates a
// canonicalization differential that is frequently abused by mail gateways and
// downstream MUAs. The body is retained byte-for-byte.
func ParseMessage(raw []byte) (*Message, error) {
	if len(raw) == 0 {
		return &Message{
			Raw:       []byte{},
			HeaderRaw: []byte{},
			Body:      []byte{},
			Headers:   nil,
		}, nil
	}

	headers := make([]HeaderField, 0, 16)
	pos := 0
	headerEnd := len(raw)
	bodyStart := len(raw)
	foundSeparator := false

	var current *HeaderField
	for pos < len(raw) {
		lineStart := pos
		relEnd := bytes.Index(raw[pos:], []byte("\r\n"))
		if relEnd < 0 {
			return nil, &ParseError{
				Offset:  pos,
				Code:    CodeMalformedMessage,
				Message: "header line is not terminated by CRLF",
			}
		}
		lineEnd := pos + relEnd
		line := raw[lineStart:lineEnd]
		if bytes.IndexByte(line, '\n') >= 0 || bytes.IndexByte(line, '\r') >= 0 {
			return nil, &ParseError{
				Offset:  lineStart,
				Code:    CodeBareLFInHeader,
				Message: "bare CR or LF appears inside a header line",
			}
		}
		for _, c := range line {
			if (c < 32 && c != '\t') || c == 127 {
				return nil, &ParseError{
					Offset:  lineStart,
					Code:    CodeMalformedMessage,
					Message: "header line contains an invalid control character",
				}
			}
		}

		if len(line) == 0 {
			headerEnd = lineStart
			bodyStart = lineEnd + 2
			foundSeparator = true
			break
		}

		next := lineEnd + 2
		if line[0] == ' ' || line[0] == '\t' {
			if current == nil {
				return nil, &ParseError{
					Offset:  lineStart,
					Code:    CodeMalformedMessage,
					Message: "folded continuation line has no preceding header field",
				}
			}
			current.Raw = raw[current.rawOffset():next]
			pos = next
			continue
		}

		colon := bytes.IndexByte(line, ':')
		if colon <= 0 {
			return nil, &ParseError{
				Offset:  lineStart,
				Code:    CodeMalformedMessage,
				Message: "header line has no field name or colon",
			}
		}
		rawName := string(line[:colon])
		if !validHeaderName(rawName) {
			return nil, &ParseError{
				Offset:  lineStart,
				Code:    CodeInvalidHeaderName,
				Message: fmt.Sprintf("invalid header field name %q", rawName),
			}
		}

		headers = append(headers, HeaderField{
			Index:   len(headers),
			Name:    strings.ToLower(rawName),
			RawName: rawName,
		})
		current = &headers[len(headers)-1]
		current.Raw = raw[lineStart:next]
		current.rawStart = lineStart
		pos = next
	}

	if !foundSeparator && len(headers) > 0 {
		if pos != len(raw) {
			return nil, &ParseError{
				Offset:  pos,
				Code:    CodeMalformedMessage,
				Message: "unterminated header block",
			}
		}
		headerEnd = len(raw)
		bodyStart = len(raw)
	}

	for i := range headers {
		headers[i].Index = i
		headers[i].Value, headers[i].RawValue = headerValues(headers[i].Raw)
		headers[i].rawStart = 0
	}

	return &Message{
		Raw:       raw,
		HeaderRaw: raw[:headerEnd],
		Body:      raw[bodyStart:],
		Headers:   headers,
	}, nil
}

// ParseRawMessage is an alias kept for callers that make the wire-byte
// distinction explicit.
func ParseRawMessage(raw []byte) (*Message, error) {
	return ParseMessage(raw)
}

func validHeaderName(name string) bool {
	if name == "" {
		return false
	}
	for i := 0; i < len(name); i++ {
		c := name[i]
		if c < 33 || c > 126 || c == ':' {
			return false
		}
	}
	return true
}

// headerValues returns the unfolded and trimmed value together with the
// unfolded, untrimmed value.
func headerValues(raw []byte) (value, rawValue string) {
	colon := bytes.IndexByte(raw, ':')
	if colon < 0 || len(raw) < colon+3 {
		return "", ""
	}
	end := len(raw) - 2
	if end < colon+1 {
		end = colon + 1
	}
	unfolded := unfoldHeaderBytes(raw[colon+1 : end])
	rawValue = string(unfolded)
	return strings.TrimSpace(rawValue), rawValue
}

func unfoldHeaderBytes(v []byte) []byte {
	var b strings.Builder
	b.Grow(len(v))
	for i := 0; i < len(v); i++ {
		if v[i] == '\r' && i+1 < len(v) && v[i+1] == '\n' {
			i++
			continue
		}
		b.WriteByte(v[i])
	}
	return []byte(b.String())
}

// The offset is kept while parsing a field, then zeroed after Values has been
// derived. It is intentionally not part of the public API.
func (h *HeaderField) rawOffset() int { return h.rawStart }

// HeadersNamed returns all fields with the given case-insensitive name.
func (m *Message) HeadersNamed(name string) []*HeaderField {
	name = strings.ToLower(name)
	var out []*HeaderField
	for i := range m.Headers {
		if m.Headers[i].Name == name {
			out = append(out, &m.Headers[i])
		}
	}
	return out
}

// HeaderValues returns all unfolded values for a header name.
func (m *Message) HeaderValues(name string) []string {
	fields := m.HeadersNamed(name)
	values := make([]string, 0, len(fields))
	for _, field := range fields {
		values = append(values, field.Value)
	}
	return values
}

// FirstHeader returns the first matching field or nil.
func (m *Message) FirstHeader(name string) *HeaderField {
	for i := range m.Headers {
		if m.Headers[i].Name == strings.ToLower(name) {
			return &m.Headers[i]
		}
	}
	return nil
}
