package dnstcp

import (
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"net"
	"sync"
)

const (
	// MinMessageSize is the fixed 12-octet DNS header length (RFC 1035).
	MinMessageSize = 12
	// MaxMessageSize is the largest DNS message a 2-octet TCP length prefix
	// can carry (RFC 7766 section 5).
	MaxMessageSize = 65535
)

var (
	// ErrShortMessage is returned for a length-prefixed frame whose DNS
	// message is shorter than the 12-octet fixed header.
	ErrShortMessage = errors.New("dnstcp: DNS message shorter than 12 octets")
	// ErrMessageTooLarge is returned when a message exceeds the 65535-octet
	// TCP wire limit.
	ErrMessageTooLarge = errors.New("dnstcp: DNS message exceeds 65535 octets")
)

// FrameReader reassembles RFC 7766 DNS-over-TCP frames out of an arbitrary
// byte stream. Each frame is a 2-octet big-endian length prefix followed by
// the message bytes. Partial reads (half packets) and coalesced frames
// (sticky packets) are handled transparently via io.ReadFull.
type FrameReader struct {
	r io.Reader
	h [2]byte
}

// NewFrameReader wraps a stream-oriented connection with a FrameReader.
func NewFrameReader(r io.Reader) *FrameReader {
	return &FrameReader{r: r}
}

// ReadFrame returns the next complete DNS message. A length field below 12
// produces an error wrapping ErrShortMessage; the caller must treat the
// connection as unrecoverable in that case.
func (f *FrameReader) ReadFrame() ([]byte, error) {
	if _, err := io.ReadFull(f.r, f.h[:]); err != nil {
		return nil, err
	}
	n := int(binary.BigEndian.Uint16(f.h[:]))
	if n < MinMessageSize {
		return nil, fmt.Errorf("%w: length prefix declares %d octets", ErrShortMessage, n)
	}
	msg := make([]byte, n)
	if _, err := io.ReadFull(f.r, msg); err != nil {
		return nil, err
	}
	return msg, nil
}

// FrameWriter emits RFC 7766 length-prefixed DNS frames. It is safe for
// concurrent use: header and payload are written under one lock so frames
// from different goroutines can never interleave on the wire.
type FrameWriter struct {
	w  io.Writer
	mu sync.Mutex
}

// NewFrameWriter wraps a stream-oriented connection with a FrameWriter.
func NewFrameWriter(w io.Writer) *FrameWriter {
	return &FrameWriter{w: w}
}

// WriteFrame writes one frame. Messages smaller than 12 octets or larger
// than 65535 octets are rejected before any byte is written.
func (f *FrameWriter) WriteFrame(msg []byte) error {
	n := len(msg)
	if n < MinMessageSize {
		return fmt.Errorf("%w: %d octets", ErrShortMessage, n)
	}
	if n > MaxMessageSize {
		return fmt.Errorf("%w: %d octets", ErrMessageTooLarge, n)
	}
	f.mu.Lock()
	defer f.mu.Unlock()
	var h [2]byte
	binary.BigEndian.PutUint16(h[:], uint16(n))
	bufs := net.Buffers{h[:], msg}
	_, err := bufs.WriteTo(f.w)
	return err
}
