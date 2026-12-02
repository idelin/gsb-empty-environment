package edhoc

import (
	"bytes"
	"fmt"
)

// ConnectionID represents C_I or C_R. EDHOC permits a CBOR byte string or a
// small integer. Keeping the canonical encoding avoids ambiguity at the wire
// and transcript layer.
type ConnectionID struct {
	set  bool
	raw  []byte
	kind CBORKind
	num  int64
	bstr []byte
}

// NewIntConnectionID constructs an integer connection identifier.
func NewIntConnectionID(v int64) ConnectionID {
	return ConnectionID{set: true, raw: encodeCBORInt(v), kind: CBORInt, num: v}
}

// NewBytesConnectionID constructs a byte-string connection identifier.
func NewBytesConnectionID(v []byte) ConnectionID {
	raw := encodeCBORLength(2, uint64(len(v)))
	raw = append(raw, v...)
	return ConnectionID{set: true, raw: raw, kind: CBORBytes, bstr: append([]byte(nil), v...)}
}

// CIDInt is a short alias for NewIntConnectionID.
func CIDInt(v int64) ConnectionID { return NewIntConnectionID(v) }

// CIDBytes is a short alias for NewBytesConnectionID.
func CIDBytes(v []byte) ConnectionID { return NewBytesConnectionID(v) }

// IsSet distinguishes a zero value from the valid integer CID 0.
func (c ConnectionID) IsSet() bool { return c.set }

// Encoded returns a copy of the canonical CBOR encoding.
func (c ConnectionID) Encoded() []byte { return append([]byte(nil), c.raw...) }

// Equal compares canonical connection identifiers.
func (c ConnectionID) Equal(other ConnectionID) bool {
	return c.set && other.set && bytes.Equal(c.raw, other.raw)
}

func (c ConnectionID) clone() ConnectionID {
	c.raw = append([]byte(nil), c.raw...)
	c.bstr = append([]byte(nil), c.bstr...)
	return c
}

// Integer returns the integer CID, if this is an integer identifier.
func (c ConnectionID) Integer() (int64, bool) {
	if !c.set || c.kind != CBORInt {
		return 0, false
	}
	return c.num, true
}

// ByteString returns the CID bytes, if this is a byte-string identifier.
func (c ConnectionID) ByteString() ([]byte, bool) {
	if !c.set || c.kind != CBORBytes {
		return nil, false
	}
	return append([]byte(nil), c.bstr...), true
}

func parseConnectionID(v *Value) (ConnectionID, error) {
	if v == nil {
		return ConnectionID{}, fmt.Errorf("%w: missing connection identifier", ErrInvalidMessage)
	}
	switch v.Kind {
	case CBORInt:
		// RFC 9528: C_I/C_R = bstr / -24...23.
		if v.Int < -24 || v.Int > 23 {
			return ConnectionID{}, fmt.Errorf("%w: integer connection identifier out of range", ErrInvalidMessage)
		}
		return NewIntConnectionID(v.Int), nil
	case CBORBytes:
		if len(v.Bytes) > 16 {
			return ConnectionID{}, fmt.Errorf("%w: connection identifier too long", ErrInvalidMessage)
		}
		return NewBytesConnectionID(v.Bytes), nil
	default:
		return ConnectionID{}, fmt.Errorf("%w: connection identifier must be int or bstr", ErrInvalidMessage)
	}
}

func validateConnectionID(c ConnectionID) error {
	if !c.IsSet() {
		return nil
	}
	switch c.kind {
	case CBORInt:
		if c.num < -24 || c.num > 23 {
			return fmt.Errorf("%w: integer connection identifier out of range", ErrInvalidMessage)
		}
	case CBORBytes:
		if len(c.bstr) > 16 {
			return fmt.Errorf("%w: connection identifier too long", ErrInvalidMessage)
		}
	default:
		return fmt.Errorf("%w: unsupported connection identifier", ErrInvalidMessage)
	}
	return nil
}
