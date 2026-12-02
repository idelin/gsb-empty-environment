package msrp

import (
	"bufio"
	"bytes"
	"errors"
	"io"
	"strings"
)

// EndLinePrefix is the seven hyphens that introduce an MSRP end line
// (RFC 4975 section 7): "-------<tid><flag>".
const EndLinePrefix = "-------"

// Continuation flags.
const (
	FlagComplete = '$' // last chunk of the message
	FlagMore     = '+' // more chunks follow
	FlagAbort    = '#' // message aborted
)

// Header is one raw header field line. Name preserves the wire casing; use
// CanonicalName for case-insensitive matching.
type Header struct {
	Name  string
	Value string
}

// CanonicalName returns the lower-cased header name.
func (h Header) CanonicalName() string { return strings.ToLower(h.Name) }

// Frame is one fully decoded MSRP request frame.
type Frame struct {
	// TID is the request-line transaction identifier.
	TID string
	// Method is one of SEND, REPORT, AUTH.
	Method string
	// Headers are the header fields in wire order.
	Headers []Header
	// ToPath is the validated To-Path URI (always present).
	ToPath *PathURI
	// FromPath is the validated From-Path URI (always present).
	FromPath *PathURI
	// MessageID is the Message-ID header value (required on SEND).
	MessageID string
	// ByteRange is the parsed Byte-Range header, or nil when absent.
	ByteRange *ByteRange
	// Payload is the exact body octets covered by Byte-Range (or the bytes
	// up to the end delimiter for range-less frames).
	Payload []byte
	// Flag is the end-line continuation flag: '$', '+' or '#'.
	Flag byte
}

// Options controls decoder limits and strictness. Zero values are normalized
// by NewDecoder to DefaultOptions.
type Options struct {
	// MaxHeaderLineBytes caps a single request/header/end line.
	MaxHeaderLineBytes int
	// MaxHeaders caps the number of header fields in a frame.
	MaxHeaders int
	// MaxPayloadBytes caps the declared Byte-Range payload length of a frame.
	MaxPayloadBytes int64
	// MaxFrameBytes caps body accumulation for range-less delimiter framing.
	MaxFrameBytes int64
	// RequireByteRangeSend rejects SEND frames that omit Byte-Range. The
	// secure relay profile enables this; the default follows RFC permissive
	// single-chunk framing.
	RequireByteRangeSend bool
}

// DefaultOptions returns the conservative built-in limits.
func DefaultOptions() Options {
	return Options{
		MaxHeaderLineBytes: 64 * 1024,
		MaxHeaders:         64,
		MaxPayloadBytes:    64 << 20,
		MaxFrameBytes:      64 << 20,
	}
}

func (o *Options) normalize() {
	d := DefaultOptions()
	if o.MaxHeaderLineBytes <= 0 {
		o.MaxHeaderLineBytes = d.MaxHeaderLineBytes
	}
	if o.MaxHeaders <= 0 {
		o.MaxHeaders = d.MaxHeaders
	}
	if o.MaxPayloadBytes <= 0 {
		o.MaxPayloadBytes = d.MaxPayloadBytes
	}
	if o.MaxFrameBytes <= 0 {
		o.MaxFrameBytes = d.MaxFrameBytes
	}
}

// Decoder is a streaming MSRP frame decoder over an io.Reader.
//
// Frames are decoded one at a time with Next. The decoder is safe for one
// goroutine per stream. A returned *Violation is fatal: the byte stream
// framing is no longer trustworthy and the connection must be terminated.
type Decoder struct {
	r      *bufio.Reader
	opts   Options
	Frames int
}

// NewDecoder wraps r with strict MSRP framing options.
func NewDecoder(r io.Reader, opts Options) *Decoder {
	opts.normalize()
	readerSize := opts.MaxHeaderLineBytes
	if readerSize < 4096 {
		readerSize = 4096
	}
	return &Decoder{r: bufio.NewReaderSize(r, readerSize), opts: opts}
}

// Next decodes the next frame. At clean end of stream it returns io.EOF.
// Any framing/policy failure returns a *Violation.
func (d *Decoder) Next() (*Frame, error) {
	requestLine, err := d.readCRLFLine()
	if err != nil {
		return nil, err
	}

	frame := &Frame{}
	if err := parseRequestLine(requestLine, frame); err != nil {
		return nil, err
	}
	tid := frame.TID

	seenCritical := make(map[string]bool, 4)
	for headerIndex := 0; ; headerIndex++ {
		line, lineErr := d.readCRLFLine()
		if lineErr != nil {
			return nil, lineErr
		}
		if len(line) == 0 {
			break // empty line terminates the header section
		}
		if headerIndex >= d.opts.MaxHeaders {
			return nil, newViolation(CodeFrameTooLarge, tid,
				"more than %d header fields", d.opts.MaxHeaders)
		}
		header, herr := parseHeaderLine(line, tid)
		if herr != nil {
			return nil, herr
		}
		canonical := header.CanonicalName()
		switch canonical {
		case "to-path", "from-path", "message-id", "byte-range":
			if seenCritical[canonical] {
				return nil, newViolation(CodeDuplicateHeader, tid,
					"duplicate critical header %q", header.Name)
			}
			seenCritical[canonical] = true
		}
		if headerIndex == 0 && canonical != "to-path" {
			return nil, newViolation(CodeHeaderOrder, tid,
				"first header must be To-Path, got %q", header.Name)
		}
		if headerIndex == 1 && canonical != "from-path" {
			return nil, newViolation(CodeHeaderOrder, tid,
				"second header must be From-Path, got %q", header.Name)
		}
		frame.Headers = append(frame.Headers, header)

		switch canonical {
		case "to-path":
			uri, perr := ParsePathURI(header.Value)
			if perr != nil {
				if v, ok := AsViolation(perr); ok {
					v.TID = tid
				}
				return nil, perr
			}
			frame.ToPath = uri
		case "from-path":
			uri, perr := ParsePathURI(header.Value)
			if perr != nil {
				if v, ok := AsViolation(perr); ok {
					v.TID = tid
				}
				return nil, perr
			}
			frame.FromPath = uri
		case "message-id":
			frame.MessageID = header.Value
		case "byte-range":
			br, berr := ParseByteRange(header.Value)
			if berr != nil {
				if v, ok := AsViolation(berr); ok {
					v.TID = tid
				}
				return nil, berr
			}
			frame.ByteRange = br
		}
	}

	if frame.ToPath == nil {
		return nil, newViolation(CodeMissingHeader, tid, "required To-Path header is absent")
	}
	if frame.FromPath == nil {
		return nil, newViolation(CodeMissingHeader, tid, "required From-Path header is absent")
	}
	if frame.Method == "SEND" {
		if frame.MessageID == "" {
			return nil, newViolation(CodeMissingMessageID, tid,
				"SEND request must carry a non-empty Message-ID header")
		}
		if d.opts.RequireByteRangeSend && frame.ByteRange == nil {
			return nil, newViolation(CodeMissingHeader, tid,
				"secure profile requires Byte-Range on every SEND frame")
		}
	}

	if frame.ByteRange != nil {
		if err := d.readRangedBody(frame); err != nil {
			return nil, err
		}
	} else {
		body, flag, err := d.readDelimitedBody(tid)
		if err != nil {
			return nil, err
		}
		frame.Payload = body
		frame.Flag = flag
	}

	d.Frames++
	return frame, nil
}

// readRangedBody performs the length-anchored framing check: exactly
// ByteRange.Length() payload octets are consumed, then the strict end line
// must follow. It also reconciles the stream against the delimiter framing
// by rejecting any end-delimiter-shaped line embedded in the payload.
func (d *Decoder) readRangedBody(frame *Frame) error {
	tid := frame.TID
	br := frame.ByteRange
	want := br.Length()
	if want > d.opts.MaxPayloadBytes {
		return newViolation(CodeFrameTooLarge, tid,
			"Byte-Range declares %d payload bytes but decoder cap is %d", want, d.opts.MaxPayloadBytes)
	}
	payload := make([]byte, want)
	n, err := io.ReadFull(d.r, payload)
	if err != nil {
		if errors.Is(err, io.EOF) || errors.Is(err, io.ErrUnexpectedEOF) {
			return newViolation(CodeTruncated, tid,
				"Byte-Range requires %d payload bytes but stream provided %d before EOF", want, n)
		}
		return err
	}

	endLine, lineErr := d.readCRLFLine()
	if lineErr != nil {
		if off, embeddedFlag, found := FindEmbeddedEndDelimiter(payload, tid); found {
			return newViolation(CodeRangeMismatch, tid,
				"forged end line (flag=%q) appears at payload offset %d while Byte-Range declares %d bytes; "+
					"delimiter boundary and Byte-Range disagree; underlying end-line error: %v",
				embeddedFlag, off, want, lineErr)
		}
		return lineErr
	}

	flag, endTID, ok := ParseEndLine(endLine)
	if !ok {
		if off, embeddedFlag, found := FindEmbeddedEndDelimiter(payload, tid); found {
			return newViolation(CodeRangeMismatch, tid,
				"forged end line (flag=%q) at payload offset %d conflicts with Byte-Range length %d; "+
					"actual trailing line %q is not a valid end line",
				embeddedFlag, off, want, string(endLine))
		}
		return newViolation(CodeBadEndLine, tid, "malformed end line %q", string(endLine))
	}
	if endTID != tid {
		return newViolation(CodeEndTIDMismatch, tid,
			"end line transaction id %q does not match request transaction id %q", endTID, tid)
	}
	if off, embeddedFlag, found := FindEmbeddedEndDelimiter(payload, tid); found {
		return newViolation(CodeForgedDelimiter, tid,
			"payload contains a forged end delimiter %s...%c\\r\\n at byte offset %d; "+
				"refusing ambiguous frame (Byte-Range length %d)",
			EndLinePrefix, embeddedFlag, off, want)
	}

	frame.Payload = payload
	frame.Flag = flag
	return nil
}

// readDelimitedBody handles frames without Byte-Range using the RFC delimiter
// scan. It reads raw LF lines until the exact CRLF end line for tid.
func (d *Decoder) readDelimitedBody(tid string) ([]byte, byte, error) {
	var body bytes.Buffer
	for {
		chunk, err := d.r.ReadBytes('\n')
		if len(chunk) > 0 {
			if flag, endTID, ok := ParseEndLineWithoutCR(chunk); ok && endTID == tid {
				return body.Bytes(), flag, nil
			}
			if flag, endTID, bare := matchBareEndLine(chunk, tid); bare {
				_ = flag
				_ = endTID
				return nil, 0, newViolation(CodeBareLineEnding, tid,
					"end line must be terminated by CRLF, got bare LF: %q", string(chunk))
			}
			if int64(body.Len()+len(chunk)) > d.opts.MaxFrameBytes {
				return nil, 0, newViolation(CodeFrameTooLarge, tid,
					"frame body exceeds MaxFrameBytes=%d", d.opts.MaxFrameBytes)
			}
			if _, werr := body.Write(chunk); werr != nil {
				return nil, 0, werr
			}
		}
		if err != nil {
			if errors.Is(err, io.EOF) {
				return nil, 0, newViolation(CodeTruncated, tid,
					"end line for tid %q not found before end of stream", tid)
			}
			return nil, 0, err
		}
	}
}

// readCRLFLine reads one line terminated by strict CRLF and returns the
// content without the CRLF. A clean zero-byte EOF returns io.EOF. A partial
// line or a bare LF is a *Violation.
func (d *Decoder) readCRLFLine() ([]byte, error) {
	chunk, err := d.r.ReadSlice('\n')
	if errors.Is(err, bufio.ErrBufferFull) {
		return nil, newViolation(CodeFrameTooLarge, "",
			"line exceeds MaxHeaderLineBytes=%d", d.opts.MaxHeaderLineBytes)
	}
	if len(chunk) == 0 {
		if err != nil {
			return nil, err // io.EOF or underlying reader error
		}
		return nil, io.EOF
	}
	if err != nil && !errors.Is(err, io.EOF) {
		return nil, err
	}
	if bytes.HasSuffix(chunk, []byte("\r\n")) {
		return chunk[:len(chunk)-2], nil
	}
	if bytes.HasSuffix(chunk, []byte("\n")) {
		return nil, newViolation(CodeBareLineEnding, "",
			"line is terminated by bare LF without CR: %q", truncateForError(chunk))
	}
	return nil, newViolation(CodeTruncated, "",
		"line is not terminated by CRLF before EOF: %q", truncateForError(chunk))
}

func truncateForError(b []byte) string {
	const max = 128
	if len(b) <= max {
		return string(b)
	}
	return string(b[:max]) + "...(truncated)"
}

func validTID(tid string) bool {
	if len(tid) < 1 || len(tid) > 64 {
		return false
	}
	for i := 0; i < len(tid); i++ {
		c := tid[i]
		switch {
		case c >= 'a' && c <= 'z':
		case c >= 'A' && c <= 'Z':
		case c >= '0' && c <= '9':
		case c == '.' || c == '+' || c == '-' || c == '=' || c == '%':
		default:
			return false
		}
	}
	return true
}

func parseRequestLine(line []byte, frame *Frame) error {
	fields := bytes.Split(line, []byte(" "))
	if len(fields) != 3 || len(fields[0]) == 0 || len(fields[1]) == 0 || len(fields[2]) == 0 {
		return newViolation(CodeBadRequestLine, "",
			"expected exactly 'MSRP <tid> <method>' with single SP separators, got %q", string(line))
	}
	if !bytes.Equal(fields[0], []byte("MSRP")) {
		return newViolation(CodeBadRequestLine, "", "request line must start with MSRP: %q", string(line))
	}
	tid := string(fields[1])
	if !validTID(tid) {
		return newViolation(CodeBadTID, tid,
			"transaction id must be 1-64 bytes of [A-Za-z0-9.+-=%%], got %q", tid)
	}
	method := string(fields[2])
	switch method {
	case "SEND", "REPORT", "AUTH":
	default:
		return newViolation(CodeBadMethod, tid, "method must be SEND, REPORT or AUTH, got %q", method)
	}
	frame.TID = tid
	frame.Method = method
	return nil
}

var tokenChars = func() [256]bool {
	var m [256]bool
	for c := byte('a'); c <= 'z'; c++ {
		m[c] = true
	}
	for c := byte('A'); c <= 'Z'; c++ {
		m[c] = true
	}
	for c := byte('0'); c <= '9'; c++ {
		m[c] = true
	}
	for _, c := range []byte("!#$%&'*+-.^_`|~") {
		m[c] = true
	}
	return m
}()

func validHeaderName(name string) bool {
	if name == "" {
		return false
	}
	for i := 0; i < len(name); i++ {
		if !tokenChars[name[i]] {
			return false
		}
	}
	return true
}

func hasDisallowedControl(s string) bool {
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c < 0x20 || c == 0x7f {
			return true
		}
	}
	return false
}

func parseHeaderLine(line []byte, tid string) (Header, error) {
	colon := bytes.IndexByte(line, ':')
	if colon <= 0 {
		return Header{}, newViolation(CodeBadHeader, tid, "header line missing ':': %q", string(line))
	}
	name := string(line[:colon])
	if !validHeaderName(name) {
		return Header{}, newViolation(CodeBadHeader, tid, "invalid header name %q", name)
	}
	value := string(line[colon+1:])
	value = strings.TrimLeft(value, " \t")
	value = strings.TrimRight(value, " \t")
	if hasDisallowedControl(value) {
		return Header{}, newViolation(CodeBadHeader, tid,
			"header value for %q contains control characters", name)
	}
	return Header{Name: name, Value: value}, nil
}

// ParseEndLine parses an end-line content (CRLF already stripped):
// "-------<tid><flag>". It returns the flag and transaction id.
func ParseEndLine(content []byte) (flag byte, tid string, ok bool) {
	if !bytes.HasPrefix(content, []byte(EndLinePrefix)) {
		return 0, "", false
	}
	rest := content[len(EndLinePrefix):]
	if len(rest) < 2 {
		return 0, "", false
	}
	flag = rest[len(rest)-1]
	if flag != FlagComplete && flag != FlagMore && flag != FlagAbort {
		return 0, "", false
	}
	tidBytes := rest[:len(rest)-1]
	if !validTID(string(tidBytes)) {
		return 0, "", false
	}
	return flag, string(tidBytes), true
}

// ParseEndLineWithoutCR parses a raw ReadBytes chunk that ends with CRLF.
func ParseEndLineWithoutCR(chunk []byte) (flag byte, tid string, ok bool) {
	if !bytes.HasSuffix(chunk, []byte("\r\n")) {
		return 0, "", false
	}
	return ParseEndLine(chunk[:len(chunk)-2])
}

// matchBareEndLine detects a chunk that is end-line-shaped but terminated by
// a bare LF (or otherwise missing CR).
func matchBareEndLine(chunk []byte, tid string) (flag byte, endTID string, bare bool) {
	trimmed := bytes.TrimSuffix(chunk, []byte("\n"))
	if bytes.Equal(trimmed, chunk) {
		return 0, "", false // no trailing LF at all
	}
	flag, endTID, ok := ParseEndLine(trimmed)
	if !ok {
		return 0, "", false
	}
	if endTID != tid {
		return 0, "", false
	}
	return flag, endTID, true
}

// FindEmbeddedEndDelimiter scans payload for an end-line-shaped sequence
// "-------<tid><flag>\r\n" at any offset. Such a sequence inside a
// Byte-Range-declared payload is a forged delimiter / smuggling attempt.
func FindEmbeddedEndDelimiter(payload []byte, tid string) (offset int, flag byte, found bool) {
	prefix := make([]byte, 0, len(EndLinePrefix)+len(tid))
	prefix = append(prefix, EndLinePrefix...)
	prefix = append(prefix, tid...)
	searchFrom := 0
	for searchFrom <= len(payload) {
		idx := bytes.Index(payload[searchFrom:], prefix)
		if idx < 0 {
			return 0, 0, false
		}
		off := searchFrom + idx
		afterPrefix := off + len(prefix)
		if afterPrefix+2 <= len(payload) {
			candidateFlag := payload[afterPrefix]
			if (candidateFlag == FlagComplete || candidateFlag == FlagMore || candidateFlag == FlagAbort) &&
				payload[afterPrefix+1] == '\r' && payload[afterPrefix+2] == '\n' {
				return off, candidateFlag, true
			}
		}
		searchFrom = off + 1
	}
	return 0, 0, false
}
