package tftpsec

import (
	"encoding/binary"
	"errors"
	"fmt"
	"strings"
)

// TFTP opcodes (RFC 1350 and RFC 2347).
const (
	OpRRQ   uint16 = 1 // Read Request
	OpWRQ   uint16 = 2 // Write Request
	OpDATA  uint16 = 3 // Data
	OpACK   uint16 = 4 // Acknowledgement
	OpERROR uint16 = 5 // Error
	OpOACK  uint16 = 6 // Option Acknowledgement (RFC 2347)
)

// TFTP error codes (RFC 1350, with code 8 from RFC 2347).
const (
	ErrCodeNotDefined       uint16 = 0
	ErrCodeFileNotFound     uint16 = 1
	ErrCodeAccessViolation  uint16 = 2
	ErrCodeDiskFull         uint16 = 3
	ErrCodeIllegalOperation uint16 = 4
	ErrCodeUnknownTID       uint16 = 5
	ErrCodeFileExists       uint16 = 6
	ErrCodeNoSuchUser       uint16 = 7
	ErrCodeBadOption        uint16 = 8
)

// Transfer modes accepted by the package. Mode matching is case-insensitive
// (RFC 1350 lists "netascii" and "octet"; clients commonly send upper case).
const (
	ModeOctet    = "octet"
	ModeNetASCII = "netascii"
)

// WireError describes a malformed or rejected TFTP datagram. Code is the
// RFC 1350/2347 ERROR code that a server should return to the sender.
type WireError struct {
	Code uint16
	Msg  string
}

func (e *WireError) Error() string {
	return fmt.Sprintf("tftpsec: %s (tftp error code %d)", e.Msg, e.Code)
}

func wireError(code uint16, format string, args ...any) error {
	return &WireError{Code: code, Msg: fmt.Sprintf(format, args...)}
}

// AsWireError returns the *WireError wrapped by err, or nil.
func AsWireError(err error) *WireError {
	var we *WireError
	if errors.As(err, &we) {
		return we
	}
	return nil
}

// Option is one null-delimited TFTP option key/value pair as carried by
// RRQ/WRQ/OACK. Keys are matched case-insensitively after lower-casing.
type Option struct {
	Key   string
	Value string
}

// Packet is the decoded representation of any TFTP opcode. Only the fields
// relevant to Opcode are populated.
type Packet struct {
	Opcode     uint16
	Filename   string   // RRQ/WRQ
	Mode       string   // RRQ/WRQ, normalized to lower case
	Options    []Option // RRQ/WRQ request options or OACK options
	Block      uint16   // DATA/ACK block number
	Data       []byte   // DATA payload (copy of the datagram bytes)
	ErrCode    uint16   // ERROR code
	ErrMessage string   // ERROR message
}

// OpcodeName returns the canonical wire name for op.
func OpcodeName(op uint16) string {
	switch op {
	case OpRRQ:
		return "RRQ"
	case OpWRQ:
		return "WRQ"
	case OpDATA:
		return "DATA"
	case OpACK:
		return "ACK"
	case OpERROR:
		return "ERROR"
	case OpOACK:
		return "OACK"
	default:
		return fmt.Sprintf("UNKNOWN(%d)", op)
	}
}

func isValidMode(mode string) bool {
	switch strings.ToLower(mode) {
	case ModeOctet, ModeNetASCII:
		return true
	default:
		return false
	}
}

// appendCString appends s followed by a NUL terminator. A NUL inside s is
// rejected because it would make the wire encoding ambiguous.
func appendCString(buf *[]byte, s string) error {
	if strings.IndexByte(s, 0) >= 0 {
		return wireError(ErrCodeIllegalOperation, "string contains a NUL byte")
	}
	*buf = append(*buf, s...)
	*buf = append(*buf, 0)
	return nil
}

func appendU16(buf *[]byte, v uint16) {
	var b [2]byte
	binary.BigEndian.PutUint16(b[:], v)
	*buf = append(*buf, b[:]...)
}

// readCString reads a NUL-terminated string starting at off. It returns the
// string and the offset immediately after the terminating NUL.
func readCString(raw []byte, off int, field string) (string, int, error) {
	idx := -1
	for i := off; i < len(raw); i++ {
		if raw[i] == 0 {
			idx = i
			break
		}
	}
	if idx < 0 {
		return "", off, wireError(ErrCodeIllegalOperation, "%s is not NUL-terminated", field)
	}
	return string(raw[off:idx]), idx + 1, nil
}

// parseOptionPairs parses zero or more key/value C-string pairs that must
// consume exactly raw[off:]. An odd number of strings or any missing
// terminator is a framing error (option smuggling / trailing garbage).
func parseOptionPairs(raw []byte, off int) ([]Option, error) {
	var opts []Option
	for off < len(raw) {
		key, next, err := readCString(raw, off, "option key")
		if err != nil {
			return nil, err
		}
		if key == "" {
			return nil, wireError(ErrCodeIllegalOperation, "empty option key")
		}
		value, nextVal, err := readCString(raw, next, "option value")
		if err != nil {
			return nil, err
		}
		opts = append(opts, Option{Key: key, Value: value})
		off = nextVal
	}
	return opts, nil
}

// Parse decodes one complete TFTP datagram using strict framing rules. It
// validates opcode ranges, NUL termination, exact lengths and option pairing;
// semantic option/policy validation is performed by ValidateOptions.
func Parse(raw []byte) (*Packet, error) {
	if len(raw) < 2 {
		return nil, wireError(ErrCodeIllegalOperation, "datagram too short: %d bytes", len(raw))
	}
	op := binary.BigEndian.Uint16(raw[0:2])
	p := &Packet{Opcode: op}
	off := 2

	switch op {
	case OpRRQ, OpWRQ:
		name, next, err := readCString(raw, off, "filename")
		if err != nil {
			return nil, err
		}
		p.Filename = name
		off = next

		mode, next, err := readCString(raw, off, "mode")
		if err != nil {
			return nil, err
		}
		if !isValidMode(mode) {
			return nil, wireError(ErrCodeIllegalOperation, "unsupported transfer mode %q (want octet or netascii)", mode)
		}
		p.Mode = strings.ToLower(mode)
		off = next

		opts, err := parseOptionPairs(raw, off)
		if err != nil {
			return nil, err
		}
		p.Options = opts

	case OpDATA:
		if len(raw) < 4 {
			return nil, wireError(ErrCodeIllegalOperation, "DATA packet truncated: %d bytes", len(raw))
		}
		p.Block = binary.BigEndian.Uint16(raw[2:4])
		p.Data = append([]byte(nil), raw[4:]...)

	case OpACK:
		if len(raw) != 4 {
			return nil, wireError(ErrCodeIllegalOperation, "ACK must be exactly 4 bytes (opcode+block), got %d", len(raw))
		}
		p.Block = binary.BigEndian.Uint16(raw[2:4])

	case OpERROR:
		if len(raw) < 4 {
			return nil, wireError(ErrCodeIllegalOperation, "ERROR packet truncated: %d bytes", len(raw))
		}
		p.ErrCode = binary.BigEndian.Uint16(raw[2:4])
		msg, next, err := readCString(raw, 4, "error message")
		if err != nil {
			return nil, err
		}
		if next != len(raw) {
			return nil, wireError(ErrCodeIllegalOperation, "trailing garbage after ERROR message (%d extra bytes)", len(raw)-next)
		}
		p.ErrMessage = msg

	case OpOACK:
		opts, err := parseOptionPairs(raw, off)
		if err != nil {
			return nil, err
		}
		p.Options = opts

	default:
		return nil, wireError(ErrCodeIllegalOperation, "unknown TFTP opcode %d", op)
	}
	return p, nil
}

// Encode serializes p into a wire datagram. The returned slice is freshly
// allocated.
func Encode(p *Packet) ([]byte, error) {
	if p == nil {
		return nil, errors.New("tftpsec: cannot encode nil packet")
	}
	var buf []byte
	appendU16(&buf, p.Opcode)

	switch p.Opcode {
	case OpRRQ, OpWRQ:
		if p.Filename == "" {
			return nil, wireError(ErrCodeIllegalOperation, "request has empty filename")
		}
		if err := appendCString(&buf, p.Filename); err != nil {
			return nil, err
		}
		mode := p.Mode
		if mode == "" {
			mode = ModeOctet
		}
		if !isValidMode(mode) {
			return nil, wireError(ErrCodeIllegalOperation, "unsupported transfer mode %q", p.Mode)
		}
		if err := appendCString(&buf, strings.ToLower(mode)); err != nil {
			return nil, err
		}
		for _, opt := range p.Options {
			if err := appendCString(&buf, opt.Key); err != nil {
				return nil, err
			}
			if err := appendCString(&buf, opt.Value); err != nil {
				return nil, err
			}
		}

	case OpDATA:
		appendU16(&buf, p.Block)
		buf = append(buf, p.Data...)

	case OpACK:
		appendU16(&buf, p.Block)

	case OpERROR:
		appendU16(&buf, p.ErrCode)
		if err := appendCString(&buf, p.ErrMessage); err != nil {
			return nil, err
		}

	case OpOACK:
		for _, opt := range p.Options {
			if err := appendCString(&buf, opt.Key); err != nil {
				return nil, err
			}
			if err := appendCString(&buf, opt.Value); err != nil {
				return nil, err
			}
		}

	default:
		return nil, wireError(ErrCodeIllegalOperation, "cannot encode unknown opcode %d", p.Opcode)
	}
	return buf, nil
}

// NewErrorPacket builds an ERROR packet.
func NewErrorPacket(code uint16, message string) *Packet {
	return &Packet{Opcode: OpERROR, ErrCode: code, ErrMessage: message}
}

// EncodeError is a convenience wrapper around Encode(NewErrorPacket(...)).
func EncodeError(code uint16, message string) ([]byte, error) {
	return Encode(NewErrorPacket(code, message))
}

// MustEncode encodes p or panics. It is intended for tests and for callers
// that construct only well-formed packets.
func MustEncode(p *Packet) []byte {
	raw, err := Encode(p)
	if err != nil {
		panic(err)
	}
	return raw
}
