package skverify

import (
	"bytes"
	"crypto/elliptic"
	"encoding/binary"
	"errors"
	"fmt"
	"math/big"
)

// SSH SK key type names from OpenSSH PROTOCOL.u2f.
const (
	TypeSKEd25519 = "sk-ssh-ed25519@openssh.com"
	TypeSKECDSA   = "sk-ecdsa-sha2-nistp256@openssh.com"
)

// Underlying algorithm identifiers embedded in the SK wire formats.
const (
	CurveNISTP256    = "nistp256"
	ECDSASigAlgoP256 = "ecdsa-sha2-nistp256"
)

// FIDO/U2F authenticator flag bits (see PROTOCOL.u2f / FIDO).
const (
	// FlagUP is the user-presence flag; SK authentication always requires it.
	FlagUP byte = 0x01
	// FlagUV is the user-verification flag (PIN/biometric); enforced on demand.
	FlagUV byte = 0x04
)

// Wire material sizes.
const (
	ed25519PublicKeySize = 32
	ed25519SignatureSize = 64
	p256CoordinateSize   = 32
	p256PointSize        = 1 + 2*p256CoordinateSize // uncompressed 0x04 || X || Y
	sha256Size           = 32

	// ChallengeDataSize is len(SHA256(application) || flags || counter || SHA256(message)).
	ChallengeDataSize = sha256Size + 1 + 4 + sha256Size
)

// Sentinel errors. Callers can use errors.Is to classify failures.
var (
	// ErrTruncated is returned when a frame ends before all declared fields.
	ErrTruncated = errors.New("skverify: truncated SSH wire data")
	// ErrTrailingBytes is returned when a frame contains unparsed bytes.
	ErrTrailingBytes = errors.New("skverify: trailing bytes after SSH frame")
	// ErrBadLength is returned when a uint32 length prefix is invalid.
	ErrBadLength = errors.New("skverify: invalid SSH string length")
	// ErrUnknownKeyType is returned for an unsupported SK key/frame type.
	ErrUnknownKeyType = errors.New("skverify: unknown SK key type")
	// ErrKeyTypeMismatch is returned when a signature frame type differs
	// from the public key type.
	ErrKeyTypeMismatch = errors.New("skverify: signature frame type does not match public key")
	// ErrInvalidKey is returned for malformed public key material.
	ErrInvalidKey = errors.New("skverify: invalid SK public key material")
	// ErrInvalidSignature is returned for malformed inner signature encoding.
	ErrInvalidSignature = errors.New("skverify: invalid SK signature encoding")
	// ErrSignatureInvalid is returned when cryptographic verification fails.
	ErrSignatureInvalid = errors.New("skverify: SK signature verification failed")
	// ErrApplicationNotAllowed is returned by Policy when the application
	// is not on the server whitelist.
	ErrApplicationNotAllowed = errors.New("skverify: application not allowed by policy")
	// ErrUPRequired is returned when the mandatory UP flag is absent.
	ErrUPRequired = errors.New("skverify: UP (user presence, 0x01) flag missing")
	// ErrUVRequired is returned when UV is required but absent.
	ErrUVRequired = errors.New("skverify: UV (user verification, 0x04) flag missing")
	// ErrCounterReplay is returned when a counter is not strictly greater
	// than the persisted counter for the same key.
	ErrCounterReplay = errors.New("skverify: signature counter did not increase strictly")
	// ErrCounterStore is returned when counter persistence fails.
	ErrCounterStore = errors.New("skverify: counter store failure")
	// ErrInvalidArgument is returned for nil/zero arguments.
	ErrInvalidArgument = errors.New("skverify: invalid argument")
)

// sshReader is a strict big-endian SSH wire reader. It never advances past
// the end of the buffer and records no implicit padding.
type sshReader struct {
	data []byte
	pos  int
}

func (r *sshReader) readByte() (byte, error) {
	if r.pos+1 > len(r.data) {
		return 0, fmt.Errorf("%w: byte at offset %d", ErrTruncated, r.pos)
	}
	v := r.data[r.pos]
	r.pos++
	return v, nil
}

func (r *sshReader) readUint32() (uint32, error) {
	if r.pos+4 > len(r.data) {
		return 0, fmt.Errorf("%w: uint32 at offset %d", ErrTruncated, r.pos)
	}
	v := binary.BigEndian.Uint32(r.data[r.pos : r.pos+4])
	r.pos += 4
	return v, nil
}

// readString reads a uint32-length-prefixed byte string. The returned slice
// aliases the input buffer.
func (r *sshReader) readString() ([]byte, error) {
	n, err := r.readUint32()
	if err != nil {
		return nil, err
	}
	remaining := len(r.data) - r.pos
	if uint64(n) > uint64(remaining) {
		return nil, fmt.Errorf("%w: string declares %d bytes but only %d remain",
			ErrTruncated, n, remaining)
	}
	out := r.data[r.pos : r.pos+int(n)]
	r.pos += int(n)
	return out, nil
}

func (r *sshReader) readStringValue() (string, error) {
	b, err := r.readString()
	if err != nil {
		return "", err
	}
	return string(b), nil
}

func (r *sshReader) trailing() int { return len(r.data) - r.pos }

// writeSSHString appends a uint32-length-prefixed string.
func writeSSHString(buf *bytes.Buffer, value []byte) {
	var length [4]byte
	binary.BigEndian.PutUint32(length[:], uint32(len(value)))
	buf.Write(length[:])
	buf.Write(value)
}

func writeSSHStringValue(buf *bytes.Buffer, value string) {
	writeSSHString(buf, []byte(value))
}

func writeSSHUint32(buf *bytes.Buffer, value uint32) {
	var raw [4]byte
	binary.BigEndian.PutUint32(raw[:], value)
	buf.Write(raw[:])
}

// writeSSHMpint appends an SSH mpint: the minimal big-endian two's
// complement encoding with a leading zero byte when the high bit is set so
// the value stays positive.
func writeSSHMpint(buf *bytes.Buffer, value *big.Int) {
	if value == nil || value.Sign() == 0 {
		writeSSHString(buf, []byte{0})
		return
	}
	raw := value.Bytes()
	if raw[0]&0x80 != 0 {
		prefixed := make([]byte, 0, len(raw)+1)
		prefixed = append(prefixed, 0x00)
		prefixed = append(prefixed, raw...)
		raw = prefixed
	}
	writeSSHString(buf, raw)
}

// PublicKey is a parsed OpenSSH SK public key blob.
//
// Exactly one of Ed25519 (for TypeSKEd25519) or Curve+Point (for
// TypeSKECDSA) is populated.
type PublicKey struct {
	// Type is the SSH key type name (TypeSKEd25519 or TypeSKECDSA).
	Type string
	// Application is the U2F/FIDO application identifier, typically
	// "ssh:<hostname>". It is covered by the hardware signature.
	Application string
	// Ed25519 is the raw 32-byte Ed25519 public key.
	Ed25519 []byte
	// Curve is the SSH curve name for the ECDSA SK type (CurveNISTP256).
	Curve string
	// Point is the uncompressed P-256 public point (0x04 || X || Y).
	Point []byte
}

// ParsePublicKey decodes a strict SSH SK public key blob. It rejects
// truncation, trailing bytes, unknown key types and malformed key material.
func ParsePublicKey(blob []byte) (*PublicKey, error) {
	reader := &sshReader{data: blob}
	keyType, err := reader.readStringValue()
	if err != nil {
		return nil, fmt.Errorf("skverify: public key type: %w", err)
	}
	key := &PublicKey{Type: keyType}

	switch keyType {
	case TypeSKEd25519:
		key.Ed25519, err = reader.readString()
		if err != nil {
			return nil, fmt.Errorf("skverify: ed25519 public key: %w", err)
		}
		key.Application, err = reader.readStringValue()
		if err != nil {
			return nil, fmt.Errorf("skverify: application: %w", err)
		}
		if len(key.Ed25519) != ed25519PublicKeySize {
			return nil, fmt.Errorf("%w: ed25519 public key must be %d bytes, got %d",
				ErrInvalidKey, ed25519PublicKeySize, len(key.Ed25519))
		}

	case TypeSKECDSA:
		key.Curve, err = reader.readStringValue()
		if err != nil {
			return nil, fmt.Errorf("skverify: curve name: %w", err)
		}
		key.Point, err = reader.readString()
		if err != nil {
			return nil, fmt.Errorf("skverify: ec point: %w", err)
		}
		key.Application, err = reader.readStringValue()
		if err != nil {
			return nil, fmt.Errorf("skverify: application: %w", err)
		}
		if key.Curve != CurveNISTP256 {
			return nil, fmt.Errorf("%w: unsupported curve %q (want %q)",
				ErrInvalidKey, key.Curve, CurveNISTP256)
		}
		if err := validateP256Point(key.Point); err != nil {
			return nil, err
		}

	default:
		return nil, fmt.Errorf("%w: %q", ErrUnknownKeyType, keyType)
	}

	if reader.trailing() != 0 {
		return nil, fmt.Errorf("%w: %d extra byte(s) in public key blob",
			ErrTrailingBytes, reader.trailing())
	}
	return key, nil
}

func validateP256Point(point []byte) error {
	if len(point) != p256PointSize {
		return fmt.Errorf("%w: P-256 point must be %d bytes (uncompressed), got %d",
			ErrInvalidKey, p256PointSize, len(point))
	}
	if point[0] != 0x04 {
		return fmt.Errorf("%w: P-256 point must use uncompressed form 0x04, got 0x%02x",
			ErrInvalidKey, point[0])
	}
	x := new(big.Int).SetBytes(point[1 : 1+p256CoordinateSize])
	y := new(big.Int).SetBytes(point[1+p256CoordinateSize:])
	if !elliptic.P256().IsOnCurve(x, y) {
		return fmt.Errorf("%w: P-256 point is not on the curve", ErrInvalidKey)
	}
	return nil
}

// MarshalSSH encodes the key back into the canonical SSH wire blob.
func (k *PublicKey) MarshalSSH() ([]byte, error) {
	if k == nil {
		return nil, fmt.Errorf("%w: nil public key", ErrInvalidArgument)
	}
	var buf bytes.Buffer
	writeSSHStringValue(&buf, k.Type)
	switch k.Type {
	case TypeSKEd25519:
		if len(k.Ed25519) != ed25519PublicKeySize {
			return nil, fmt.Errorf("%w: ed25519 public key must be %d bytes, got %d",
				ErrInvalidKey, ed25519PublicKeySize, len(k.Ed25519))
		}
		writeSSHString(&buf, k.Ed25519)
		writeSSHStringValue(&buf, k.Application)

	case TypeSKECDSA:
		if k.Curve != CurveNISTP256 {
			return nil, fmt.Errorf("%w: unsupported curve %q", ErrInvalidKey, k.Curve)
		}
		if err := validateP256Point(k.Point); err != nil {
			return nil, err
		}
		writeSSHStringValue(&buf, k.Curve)
		writeSSHString(&buf, k.Point)
		writeSSHStringValue(&buf, k.Application)

	default:
		return nil, fmt.Errorf("%w: %q", ErrUnknownKeyType, k.Type)
	}
	return buf.Bytes(), nil
}

// SignatureFrame is a parsed PROTOCOL.u2f SK signature frame.
type SignatureFrame struct {
	// Type is the SK key type name (must match the public key Type).
	Type string
	// InnerSignature is the inner signature string content: a raw
	// 64-byte Ed25519 signature for TypeSKEd25519, or an SSH-encoded
	// ECDSA signature blob for TypeSKECDSA.
	InnerSignature []byte
	// Flags is the 1-byte authenticator flags field.
	Flags byte
	// Counter is the 4-byte big-endian signature counter.
	Counter uint32
}

// ParseSignatureFrame decodes a strict SK signature frame. It rejects
// truncation, trailing bytes and unknown frame types.
func ParseSignatureFrame(blob []byte) (*SignatureFrame, error) {
	reader := &sshReader{data: blob}
	frameType, err := reader.readStringValue()
	if err != nil {
		return nil, fmt.Errorf("skverify: signature type: %w", err)
	}
	if frameType != TypeSKEd25519 && frameType != TypeSKECDSA {
		return nil, fmt.Errorf("%w: %q", ErrUnknownKeyType, frameType)
	}
	inner, err := reader.readString()
	if err != nil {
		return nil, fmt.Errorf("skverify: inner signature: %w", err)
	}
	flags, err := reader.readByte()
	if err != nil {
		return nil, fmt.Errorf("skverify: flags: %w", err)
	}
	counter, err := reader.readUint32()
	if err != nil {
		return nil, fmt.Errorf("skverify: counter: %w", err)
	}
	if reader.trailing() != 0 {
		return nil, fmt.Errorf("%w: %d extra byte(s) after signature counter",
			ErrTrailingBytes, reader.trailing())
	}
	return &SignatureFrame{
		Type:           frameType,
		InnerSignature: inner,
		Flags:          flags,
		Counter:        counter,
	}, nil
}

// MarshalSSH encodes the frame into its SSH wire representation.
func (f *SignatureFrame) MarshalSSH() ([]byte, error) {
	if f == nil {
		return nil, fmt.Errorf("%w: nil signature frame", ErrInvalidArgument)
	}
	if f.Type != TypeSKEd25519 && f.Type != TypeSKECDSA {
		return nil, fmt.Errorf("%w: %q", ErrUnknownKeyType, f.Type)
	}
	var buf bytes.Buffer
	writeSSHStringValue(&buf, f.Type)
	writeSSHString(&buf, f.InnerSignature)
	buf.WriteByte(f.Flags)
	writeSSHUint32(&buf, f.Counter)
	return buf.Bytes(), nil
}

// EncodeECDSAInner builds the SSH-encoded ECDSA inner signature carried by
// an sk-ecdsa-sha2-nistp256 frame:
//
//	string "ecdsa-sha2-nistp256" || mpint r || mpint s
func EncodeECDSAInner(r, s *big.Int) []byte {
	var buf bytes.Buffer
	writeSSHStringValue(&buf, ECDSASigAlgoP256)
	writeSSHMpint(&buf, r)
	writeSSHMpint(&buf, s)
	return buf.Bytes()
}

// DecodeECDSAInner parses the SSH-encoded ECDSA inner signature and returns
// r and s. It enforces the algorithm identifier and rejects trailing bytes.
func DecodeECDSAInner(inner []byte) (r, s *big.Int, err error) {
	reader := &sshReader{data: inner}
	algorithm, err := reader.readStringValue()
	if err != nil {
		return nil, nil, fmt.Errorf("skverify: ecdsa inner algorithm: %w", err)
	}
	if algorithm != ECDSASigAlgoP256 {
		return nil, nil, fmt.Errorf("%w: expected %q, got %q",
			ErrInvalidSignature, ECDSASigAlgoP256, algorithm)
	}
	rBytes, err := reader.readString()
	if err != nil {
		return nil, nil, fmt.Errorf("skverify: ecdsa r: %w", err)
	}
	sBytes, err := reader.readString()
	if err != nil {
		return nil, nil, fmt.Errorf("skverify: ecdsa s: %w", err)
	}
	if reader.trailing() != 0 {
		return nil, nil, fmt.Errorf("%w: %d extra byte(s) in ecdsa inner signature",
			ErrTrailingBytes, reader.trailing())
	}
	r = new(big.Int).SetBytes(rBytes)
	s = new(big.Int).SetBytes(sBytes)
	if r.Sign() <= 0 || s.Sign() <= 0 {
		return nil, nil, fmt.Errorf("%w: r and s must be positive", ErrInvalidSignature)
	}
	return r, s, nil
}

// DecodeEd25519Inner returns the raw Ed25519 signature from an Ed25519 SK
// inner signature string, enforcing the fixed 64-byte size.
func DecodeEd25519Inner(inner []byte) ([]byte, error) {
	if len(inner) != ed25519SignatureSize {
		return nil, fmt.Errorf("%w: ed25519 inner signature must be %d bytes, got %d",
			ErrInvalidSignature, ed25519SignatureSize, len(inner))
	}
	return inner, nil
}
