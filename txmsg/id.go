package txmsg

import (
	"crypto/rand"
	"encoding/hex"
)

// IDGenerator produces globally unique transaction identifiers.
type IDGenerator interface {
	NewTxID() (string, error)
}

// UUIDv4Generator emits RFC 4122 version-4 UUIDs rendered in canonical
// 8-4-4-4-12 hex form. Randomness comes from crypto/rand, so identifiers are
// unique across processes without any coordinator.
type UUIDv4Generator struct{}

// NewUUIDv4Generator returns the default generator.
func NewUUIDv4Generator() UUIDv4Generator { return UUIDv4Generator{} }

// NewTxID returns a fresh random UUID.
func (UUIDv4Generator) NewTxID() (string, error) {
	var b [16]byte
	if _, err := rand.Read(b[:]); err != nil {
		return "", err
	}
	// Set version 4 and the RFC 4122 variant bits.
	b[6] = (b[6] & 0x0f) | 0x40
	b[8] = (b[8] & 0x3f) | 0x80
	return formatUUID(b[:]), nil
}

func formatUUID(b []byte) string {
	const dash = byte('-')
	out := make([]byte, 36)
	hex.Encode(out[0:8], b[0:4])
	out[8] = dash
	hex.Encode(out[9:13], b[4:6])
	out[13] = dash
	hex.Encode(out[14:18], b[6:8])
	out[18] = dash
	hex.Encode(out[19:23], b[8:10])
	out[23] = dash
	hex.Encode(out[24:36], b[10:16])
	return string(out)
}
