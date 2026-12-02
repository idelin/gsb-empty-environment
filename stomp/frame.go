// Package stomp implements a STOMP 1.2 frame codec and a session state
// coordinator using only the Go standard library.
//
// The codec layer (Frame, Header, Encoder, Decoder) handles the STOMP 1.2 wire
// format, including header escape sequences, binary content-length bodies,
// NUL-terminated text bodies and heartbeat blank lines. The session layer
// (Session) coordinates per-subscription acknowledgement backlogs, the three
// acknowledgement modes and transactional buffering with atomic rollback.
package stomp

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"strconv"
	"strings"
)

// STOMP 1.2 commands.
const (
	// Client -> server.
	CmdSend        = "SEND"
	CmdSubscribe   = "SUBSCRIBE"
	CmdUnsubscribe = "UNSUBSCRIBE"
	CmdBegin       = "BEGIN"
	CmdCommit      = "COMMIT"
	CmdAbort       = "ABORT"
	CmdAck         = "ACK"
	CmdNack        = "NACK"
	CmdDisconnect  = "DISCONNECT"
	CmdConnect     = "CONNECT"
	CmdStomp       = "STOMP"

	// Server -> client.
	CmdConnected = "CONNECTED"
	CmdMessage   = "MESSAGE"
	CmdReceipt   = "RECEIPT"
	CmdError     = "ERROR"
)

// Well-known STOMP 1.2 header names.
const (
	HeaderAcceptVersion = "accept-version"
	HeaderHost          = "host"
	HeaderVersion       = "version"
	HeaderHeartBeat     = "heart-beat"
	HeaderLogin         = "login"
	HeaderPasscode      = "passcode"
	HeaderDestination   = "destination"
	HeaderID            = "id"
	HeaderAck           = "ack"
	HeaderSubscription  = "subscription"
	HeaderMessageID     = "message-id"
	HeaderTransaction   = "transaction"
	HeaderReceipt       = "receipt"
	HeaderReceiptID     = "receipt-id"
	HeaderContentLength = "content-length"
	HeaderContentType   = "content-type"
	HeaderSession       = "session"
	HeaderServer        = "server"
	HeaderMessage       = "message"
)

// Header is an ordered, multi-set collection of header key/value pairs.
// STOMP 1.2 permits repeated header names; the first occurrence is the
// authoritative value and later occurrences are retained but ignored by Get.
type Header struct {
	keys []string
	vals []string
}

// NewHeader builds a Header from alternating key/value arguments.
func NewHeader(kv ...string) *Header {
	if len(kv)%2 != 0 {
		panic("stomp: NewHeader requires an even number of arguments")
	}
	h := &Header{
		keys: make([]string, 0, len(kv)/2),
		vals: make([]string, 0, len(kv)/2),
	}
	for i := 0; i < len(kv); i += 2 {
		h.Add(kv[i], kv[i+1])
	}
	return h
}

// Len returns the number of header entries, including repeated names.
func (h *Header) Len() int { return len(h.keys) }

// At returns the key and value at position i.
func (h *Header) At(i int) (key, value string) {
	return h.keys[i], h.vals[i]
}

// Get returns the first value stored under key and whether it exists.
func (h *Header) Get(key string) (string, bool) {
	for i, k := range h.keys {
		if k == key {
			return h.vals[i], true
		}
	}
	return "", false
}

// Has reports whether at least one entry uses key.
func (h *Header) Has(key string) bool {
	for _, k := range h.keys {
		if k == key {
			return true
		}
	}
	return false
}

// Add appends a new header entry without removing existing occurrences.
func (h *Header) Add(key, value string) {
	h.keys = append(h.keys, key)
	h.vals = append(h.vals, value)
}

// Set replaces the first occurrence of key with value and removes every later
// occurrence, or appends the entry when the key is absent.
func (h *Header) Set(key, value string) {
	seen := false
	keys := h.keys[:0]
	vals := h.vals[:0]
	for i, k := range h.keys {
		if k != key {
			keys = append(keys, k)
			vals = append(vals, h.vals[i])
			continue
		}
		if !seen {
			keys = append(keys, key)
			vals = append(vals, value)
			seen = true
		}
	}
	if !seen {
		keys = append(keys, key)
		vals = append(vals, value)
	}
	h.keys, h.vals = keys, vals
}

// Clone returns a deep copy of the header.
func (h *Header) Clone() *Header {
	clone := &Header{
		keys: append([]string(nil), h.keys...),
		vals: append([]string(nil), h.vals...),
	}
	return clone
}

// Frame is one STOMP 1.2 frame.
type Frame struct {
	Command string
	Header  *Header
	Body    []byte
}

// Encoder writes STOMP 1.2 frames to an output stream.
type Encoder struct {
	w io.Writer
}

// NewEncoder returns an Encoder writing to w.
func NewEncoder(w io.Writer) *Encoder { return &Encoder{w: w} }

// Encode serializes f without touching any stream.
func Encode(f *Frame) ([]byte, error) {
	var buf bytes.Buffer
	if err := NewEncoder(&buf).Write(f); err != nil {
		return nil, err
	}
	return buf.Bytes(), nil
}

// Write serializes a single frame. When the body contains NUL octets a
// content-length header is added automatically so binary payloads round-trip;
// an explicitly supplied content-length must match the body length.
func (e *Encoder) Write(f *Frame) error {
	if f == nil {
		return errors.New("stomp: cannot encode nil frame")
	}
	header := f.Header
	if header == nil {
		header = NewHeader()
	}
	if cl, ok := header.Get(HeaderContentLength); ok {
		n, err := strconv.Atoi(cl)
		if err != nil || n < 0 {
			return fmt.Errorf("stomp: invalid %s header %q", HeaderContentLength, cl)
		}
		if n != len(f.Body) {
			return fmt.Errorf("stomp: %s (%d) does not match body length (%d)",
				HeaderContentLength, n, len(f.Body))
		}
	} else if bytes.IndexByte(f.Body, 0) >= 0 {
		header = header.Clone()
		header.Set(HeaderContentLength, strconv.Itoa(len(f.Body)))
	}

	var buf bytes.Buffer
	buf.WriteString(f.Command)
	buf.WriteByte('\n')
	for i := 0; i < header.Len(); i++ {
		key, val := header.At(i)
		if strings.IndexByte(key, 0) >= 0 || strings.IndexByte(val, 0) >= 0 {
			return errors.New("stomp: header names and values must not contain NUL octets")
		}
		buf.WriteString(encodeHeaderValue(key))
		buf.WriteByte(':')
		buf.WriteString(encodeHeaderValue(val))
		buf.WriteByte('\n')
	}
	buf.WriteByte('\n')
	buf.Write(f.Body)
	buf.WriteByte(0)

	_, err := e.w.Write(buf.Bytes())
	return err
}

func encodeHeaderValue(s string) string {
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		switch s[i] {
		case '\\':
			b.WriteString(`\\`)
		case '\r':
			b.WriteString(`\r`)
		case '\n':
			b.WriteString(`\n`)
		case ':':
			b.WriteString(`\c`)
		default:
			b.WriteByte(s[i])
		}
	}
	return b.String()
}

// decodeHeaderValue reverses the STOMP 1.2 header escape rules. Only the four
// documented escape sequences are legal; any other backslash sequence is a
// protocol error.
func decodeHeaderValue(s string) (string, error) {
	var b strings.Builder
	b.Grow(len(s))
	for i := 0; i < len(s); i++ {
		c := s[i]
		if c != '\\' {
			b.WriteByte(c)
			continue
		}
		i++
		if i >= len(s) {
			return "", errors.New("stomp: header value ends with a trailing escape character")
		}
		switch s[i] {
		case '\\':
			b.WriteByte('\\')
		case 'c':
			b.WriteByte(':')
		case 'n':
			b.WriteByte('\n')
		case 'r':
			b.WriteByte('\r')
		default:
			return "", fmt.Errorf("stomp: invalid header escape sequence %q",
				"\\"+string(s[i]))
		}
	}
	return b.String(), nil
}
