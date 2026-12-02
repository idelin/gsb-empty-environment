package stomp

import (
	"bytes"
	"errors"
	"fmt"
	"io"
	"strconv"
)

// Codec errors.
var (
	// ErrFrameTooLarge is returned when a frame exceeds Decoder.MaxHeaderBytes
	// or MaxBodyBytes.
	ErrFrameTooLarge = errors.New("stomp: frame exceeds configured size limit")
)

// Decoder reads STOMP 1.2 frames from a stream. It performs no internal
// buffering beyond a single Read call, so frames may arrive split across any
// number of TCP segments or glued together without special handling.
type Decoder struct {
	r io.Reader

	// pending holds at most one byte read ahead (e.g. after a frame's NUL)
	// that belongs to the next read.
	pending    byte
	hasPending bool

	// MaxHeaderBytes limits the combined size of the command line and headers.
	// Zero means no limit.
	MaxHeaderBytes int

	// MaxBodyBytes limits the decoded frame body. Zero means no limit.
	MaxBodyBytes int

	// Heartbeats counts heartbeat blank lines consumed while reading frames.
	Heartbeats int64
}

// NewDecoder returns a Decoder reading from r.
func NewDecoder(r io.Reader) *Decoder {
	return &Decoder{r: r}
}

// Read returns the next frame. Heartbeat blank lines (CRLF and/or LF) are
// consumed transparently and counted in Heartbeats.
func (d *Decoder) Read() (*Frame, error) {
	var line []byte
	var heartbeatCount int64
	for {
		var err error
		line, err = d.readLine()
		if err != nil {
			return nil, err
		}
		if len(line) != 0 {
			break
		}
		heartbeatCount++
	}
	d.Heartbeats += heartbeatCount

	frame := &Frame{Command: string(line), Header: NewHeader()}

	for {
		line, err := d.readLine()
		if err != nil {
			return nil, err
		}
		if len(line) == 0 {
			break // end of headers
		}
		key, val, ok := bytes.Cut(line, []byte{':'})
		if !ok {
			return nil, fmt.Errorf("stomp: malformed header line %q: missing colon", line)
		}
		decodedKey, err := decodeHeaderValue(string(key))
		if err != nil {
			return nil, err
		}
		decodedVal, err := decodeHeaderValue(string(val))
		if err != nil {
			return nil, err
		}
		// STOMP 1.2: if a header name repeats, only the first occurrence is
		// retained. Values are taken verbatim; leading/trailing spaces matter.
		if !frame.Header.Has(decodedKey) {
			frame.Header.Add(decodedKey, decodedVal)
		}
	}

	if cl, ok := frame.Header.Get(HeaderContentLength); ok {
		n, err := strconv.Atoi(cl)
		if err != nil || n < 0 {
			return nil, fmt.Errorf("stomp: invalid %s header %q", HeaderContentLength, cl)
		}
		if d.MaxBodyBytes > 0 && n > d.MaxBodyBytes {
			return nil, ErrFrameTooLarge
		}
		body := make([]byte, n)
		if err := d.readFull(body); err != nil {
			return nil, err
		}
		if err := d.expectNUL(); err != nil {
			return nil, err
		}
		d.consumeTrailingEOL()
		frame.Body = body
		return frame, nil
	}

	// No content-length: the body runs until the terminating NUL octet.
	var body bytes.Buffer
	one := make([]byte, 1)
	for {
		if d.MaxBodyBytes > 0 && body.Len() >= d.MaxBodyBytes {
			return nil, ErrFrameTooLarge
		}
		if !d.nextByte(one) {
			return nil, io.EOF
		}
		if one[0] == 0 {
			d.consumeTrailingEOL()
			frame.Body = body.Bytes()
			return frame, nil
		}
		body.WriteByte(one[0])
	}
}

// readLine reads one line terminated by LF. The optional CR preceding LF is
// stripped per the STOMP 1.2 EOL definition; a CR anywhere else is illegal.
func (d *Decoder) readLine() ([]byte, error) {
	var line []byte
	one := make([]byte, 1)
	for {
		if d.MaxHeaderBytes > 0 && len(line) >= d.MaxHeaderBytes {
			return nil, ErrFrameTooLarge
		}
		if !d.nextByte(one) {
			return nil, io.EOF
		}
		switch one[0] {
		case '\n':
			return line, nil
		case '\r':
			if !d.nextByte(one) {
				return nil, io.EOF
			}
			if one[0] != '\n' {
				return nil, errors.New("stomp: carriage return not followed by line feed")
			}
			return line, nil
		default:
			line = append(line, one[0])
		}
	}
}

// nextByte reads one byte, transparently serving any buffered pending byte.
func (d *Decoder) nextByte(one []byte) bool {
	if d.hasPending {
		one[0] = d.pending
		d.hasPending = false
		return true
	}
	_, err := io.ReadFull(d.r, one)
	return err == nil
}

// consumeTrailingEOL removes the single optional EOL that STOMP 1.2 permits
// immediately after a frame's NUL octet. Any other byte is buffered so the
// next read sees it as the start of the next frame or a heartbeat line.
func (d *Decoder) consumeTrailingEOL() {
	one := make([]byte, 1)
	if !d.nextByte(one) {
		return
	}
	if one[0] == '\n' {
		return
	}
	if one[0] == '\r' {
		if d.nextByte(one) && one[0] == '\n' {
			return
		}
	}
	d.pending = one[0]
	d.hasPending = true
}

func (d *Decoder) readFull(buf []byte) error {
	for i := range buf {
		one := make([]byte, 1)
		if !d.nextByte(one) {
			return io.EOF
		}
		buf[i] = one[0]
	}
	return nil
}

func (d *Decoder) expectNUL() error {
	one := make([]byte, 1)
	if !d.nextByte(one) {
		return io.EOF
	}
	if one[0] != 0 {
		return fmt.Errorf("stomp: frame body not terminated by NUL, got %#x", one[0])
	}
	return nil
}
