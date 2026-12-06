package hip

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/hmac"
	"crypto/rand"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"fmt"
	"io"
	"math/big"
)

const (
	// HITSuiteECDSA_P256_SHA256 is the HIT suite used by this package.
	HITSuiteECDSA_P256_SHA256 uint8 = 1
	// HIAlgorithmECDSA is the RFC 7401 HI Algorithm value for ECDSA.
	HIAlgorithmECDSA uint16 = 7
	// ECDSACurveP256 is the RFC 7401 NIST P-256 curve label.
	ECDSACurveP256 uint16 = 1
	// DHGroupP256 is the RFC 7401 DH Group ID for NIST P-256.
	DHGroupP256 uint8 = 7
)

// ORCHIDv2ContextID is the HIPv2 ORCHID context identifier from RFC 7401.
var ORCHIDv2ContextID = [16]byte{
	0xf0, 0xef, 0xf0, 0x2f, 0xbf, 0xf4, 0x3d, 0x0f,
	0xe7, 0x93, 0x0c, 0x3c, 0x6e, 0x61, 0x74, 0xea,
}

// ORCHIDv2Prefix is the fixed 28-bit 2001:20::/28 prefix.
const ORCHIDv2Prefix uint32 = 0x20010020

// DeriveORCHIDv2 derives a 128-bit ORCHIDv2. The four-bit OGA ID is
// placed immediately after the fixed 28-bit prefix. The final 96 bits are
// the middle 96 bits of SHA-256(Context ID | input), as RFC 7343 requires.
func DeriveORCHIDv2(input []byte, ogaID uint8) (HIT, error) {
	var out HIT
	if ogaID > 0x0f {
		return out, fmt.Errorf("%w: OGA ID %d does not fit in four bits", ErrBadHIT, ogaID)
	}
	h := sha256.New()
	h.Write(ORCHIDv2ContextID[:])
	h.Write(input)
	sum := h.Sum(nil)
	binary.BigEndian.PutUint32(out[:4], ORCHIDv2Prefix|uint32(ogaID))
	copy(out[4:], sum[10:22])
	return out, nil
}

// ValidateORCHIDv2 checks the fixed prefix and the suite/OGA nibble.
func ValidateORCHIDv2(hit HIT, ogaID uint8) error {
	if hit.IsZero() {
		return ErrBadHIT
	}
	prefix := binary.BigEndian.Uint32(hit[:4])
	if prefix&0xfffffff0 != ORCHIDv2Prefix {
		return fmt.Errorf("%w: not in 2001:20::/28", ErrBadHIT)
	}
	if uint8(prefix&0x0f) != ogaID {
		return fmt.Errorf("%w: HIT suite %d, want %d", ErrBadHIT, prefix&0x0f, ogaID)
	}
	return nil
}

// EncodePublicKey returns the RFC 6090 affine encoding x || y without
// the SEC1 0x04 prefix.
func EncodePublicKey(pub *ecdsa.PublicKey) ([]byte, error) {
	if pub == nil || pub.Curve != elliptic.P256() || pub.X == nil || pub.Y == nil {
		return nil, fmt.Errorf("%w: public key is not P-256", ErrBadHostID)
	}
	if !pub.Curve.IsOnCurve(pub.X, pub.Y) {
		return nil, fmt.Errorf("%w: public key point is off curve", ErrBadHostID)
	}
	params := elliptic.P256().Params()
	if pub.X.Sign() < 0 || pub.Y.Sign() < 0 || pub.X.Cmp(params.P) >= 0 || pub.Y.Cmp(params.P) >= 0 {
		return nil, fmt.Errorf("%w: public key coordinates out of range", ErrBadHostID)
	}
	raw := make([]byte, 64)
	copy(raw[0:32], leftPad32(pub.X))
	copy(raw[32:64], leftPad32(pub.Y))
	return raw, nil
}

func leftPad32(n *big.Int) []byte {
	b := n.Bytes()
	out := make([]byte, 32)
	if len(b) > 32 {
		b = b[len(b)-32:]
	}
	copy(out[32-len(b):], b)
	return out
}

// DecodePublicKey parses x || y or 0x04 || x || y and validates the P-256
// curve equation before returning the key.
func DecodePublicKey(raw []byte) (*ecdsa.PublicKey, error) {
	switch len(raw) {
	case 64:
	case 65:
		if raw[0] != 0x04 {
			return nil, fmt.Errorf("%w: unsupported EC point form", ErrBadHostID)
		}
		raw = raw[1:]
	default:
		return nil, fmt.Errorf("%w: P-256 key must be 64 or 65 bytes", ErrBadHostID)
	}
	x := new(big.Int).SetBytes(raw[:32])
	y := new(big.Int).SetBytes(raw[32:])
	params := elliptic.P256().Params()
	if x.Sign() < 0 || y.Sign() < 0 || x.Cmp(params.P) >= 0 || y.Cmp(params.P) >= 0 {
		return nil, fmt.Errorf("%w: public key coordinates out of range", ErrBadHostID)
	}
	if !elliptic.P256().IsOnCurve(x, y) {
		return nil, fmt.Errorf("%w: public key point is off curve", ErrBadHostID)
	}
	return &ecdsa.PublicKey{Curve: elliptic.P256(), X: x, Y: y}, nil
}

// HostIDValue encodes a HOST_ID parameter value: the two-byte HI algorithm
// followed by the RFC 6090 x || y public key encoding.
func HostIDValue(pub *ecdsa.PublicKey) ([]byte, error) {
	key, err := EncodePublicKey(pub)
	if err != nil {
		return nil, err
	}
	out := make([]byte, 2+len(key))
	binary.BigEndian.PutUint16(out[:2], HIAlgorithmECDSA)
	copy(out[2:], key)
	return out, nil
}

// ParseHostID parses a HOST_ID value and returns its P-256 key. It accepts
// both the RFC 7401 ECDSA algorithm label and the P-256 curve label; the
// key encoding itself is unambiguous because only P-256 keys are accepted.
func ParseHostID(value []byte) (*ecdsa.PublicKey, error) {
	if len(value) < 3 {
		return nil, fmt.Errorf("%w: HOST_ID is too short", ErrBadHostID)
	}
	label := binary.BigEndian.Uint16(value[:2])
	if label != HIAlgorithmECDSA && label != ECDSACurveP256 {
		return nil, fmt.Errorf("%w: unsupported HI algorithm %d", ErrBadHostID, label)
	}
	key, err := DecodePublicKey(value[2:])
	if err != nil {
		return nil, err
	}
	return key, nil
}

// HITFromPublicKey derives the HIT for a P-256 ECDSA Host Identity.
func HITFromPublicKey(pub *ecdsa.PublicKey) (HIT, error) {
	key, err := EncodePublicKey(pub)
	if err != nil {
		return HIT{}, err
	}
	return DeriveORCHIDv2(key, HITSuiteECDSA_P256_SHA256)
}

// DeriveHIT is an alias for HITFromPublicKey.
func DeriveHIT(pub *ecdsa.PublicKey) (HIT, error) { return HITFromPublicKey(pub) }

// ComputeHIT is an alias for HITFromPublicKey.
func ComputeHIT(pub *ecdsa.PublicKey) (HIT, error) { return HITFromPublicKey(pub) }

// HITFromHostID derives the HIT from a HOST_ID parameter value.
func HITFromHostID(value []byte) (HIT, error) {
	pub, err := ParseHostID(value)
	if err != nil {
		return HIT{}, err
	}
	return HITFromPublicKey(pub)
}

// VerifyHostIDBinding proves that the HOST_ID contains the public key whose
// ORCHIDv2 HIT is senderHIT. This is the anti-impersonation check.
func VerifyHostIDBinding(value []byte, senderHIT HIT) (*ecdsa.PublicKey, error) {
	pub, err := ParseHostID(value)
	if err != nil {
		return nil, err
	}
	got, err := HITFromPublicKey(pub)
	if err != nil {
		return nil, err
	}
	if !hmac.Equal(got[:], senderHIT[:]) {
		return nil, ErrBadHIT
	}
	if err := ValidateORCHIDv2(senderHIT, HITSuiteECDSA_P256_SHA256); err != nil {
		return nil, err
	}
	return pub, nil
}

// HostIdentity is a P-256 ECDSA identity and its derived HIPv2 values.
type HostIdentity struct {
	PrivateKey *ecdsa.PrivateKey
	PublicKey  *ecdsa.PublicKey
	HIT        HIT
	HostID     []byte // HOST_ID parameter value
}

// NewHostIdentity derives the HIT and HOST_ID parameter for a private key.
func NewHostIdentity(priv *ecdsa.PrivateKey) (*HostIdentity, error) {
	if priv == nil || priv.Curve != elliptic.P256() || priv.D == nil || priv.PublicKey.Curve != elliptic.P256() {
		return nil, fmt.Errorf("%w: private key is not P-256", ErrBadHostID)
	}
	pub := &priv.PublicKey
	id := &HostIdentity{
		PrivateKey: priv,
		PublicKey:  pub,
	}
	hit, err := HITFromPublicKey(pub)
	if err != nil {
		return nil, err
	}
	id.HIT = hit
	hostID, err := HostIDValue(pub)
	if err != nil {
		return nil, err
	}
	id.HostID = hostID
	return id, nil
}

// GenerateHostIdentity creates a fresh P-256 ECDSA Host Identity.
func GenerateHostIdentity() (*HostIdentity, error) {
	priv, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		return nil, err
	}
	return NewHostIdentity(priv)
}

// ECDHSharedSecret computes the P-256 ECDH shared secret. The returned
// bytes are the fixed-width 32-byte affine x coordinate.
func ECDHSharedSecret(priv *ecdsa.PrivateKey, peer *ecdsa.PublicKey) ([]byte, error) {
	if priv == nil || priv.Curve != elliptic.P256() || priv.D == nil {
		return nil, fmt.Errorf("%w: local key is not P-256", ErrKeyAgreement)
	}
	if peer == nil || peer.Curve != elliptic.P256() || peer.X == nil || peer.Y == nil ||
		!peer.Curve.IsOnCurve(peer.X, peer.Y) {
		return nil, fmt.Errorf("%w: peer key is not a valid P-256 point", ErrKeyAgreement)
	}
	params := elliptic.P256().Params()
	if peer.X.Sign() < 0 || peer.Y.Sign() < 0 || peer.X.Cmp(params.P) >= 0 || peer.Y.Cmp(params.P) >= 0 {
		return nil, fmt.Errorf("%w: peer key coordinates out of range", ErrKeyAgreement)
	}
	x, _ := elliptic.P256().ScalarMult(peer.X, peer.Y, priv.D.Bytes())
	if x == nil {
		return nil, ErrKeyAgreement
	}
	return leftPad32(x), nil
}

// DiffieHellmanValue encodes the DIFFIE_HELLMAN parameter value:
// one-byte Group ID, two-byte Public Value Length, then the public value.
func DiffieHellmanValue(group uint8, public []byte) ([]byte, error) {
	if len(public) > 0xffff {
		return nil, fmt.Errorf("%w: DH public value too large", ErrBadParameter)
	}
	out := make([]byte, 3+len(public))
	out[0] = group
	binary.BigEndian.PutUint16(out[1:3], uint16(len(public)))
	copy(out[3:], public)
	return out, nil
}

// ParseDiffieHellmanValue parses a DIFFIE_HELLMAN parameter value.
func ParseDiffieHellmanValue(value []byte) (group uint8, public []byte, err error) {
	if len(value) < 3 {
		return 0, nil, fmt.Errorf("%w: DIFFIE_HELLMAN is too short", ErrBadParameter)
	}
	group = value[0]
	length := int(binary.BigEndian.Uint16(value[1:3]))
	if length != len(value)-3 {
		return 0, nil, fmt.Errorf("%w: DIFFIE_HELLMAN length mismatch", ErrBadParameter)
	}
	return group, append([]byte(nil), value[3:]...), nil
}

// DeriveKeyMaterial implements the RFC 7401 KEYMAT expansion with SHA-256.
// The two HITs are sorted before use, making the result independent of role.
func DeriveKeyMaterial(sharedSecret []byte, initiatorHIT, responderHIT HIT, size int) ([]byte, error) {
	if len(sharedSecret) == 0 || size <= 0 || size > 255*sha256.Size {
		return nil, fmt.Errorf("%w: size %d", ErrInvalidKeyMaterial, size)
	}
	low, high := initiatorHIT, responderHIT
	if bytes.Compare(low[:], high[:]) > 0 {
		low, high = high, low
	}
	out := make([]byte, 0, size)
	var prev []byte
	for counter := 1; len(out) < size; counter++ {
		h := sha256.New()
		h.Write(sharedSecret)
		if counter == 1 {
			h.Write(low[:])
			h.Write(high[:])
		} else {
			h.Write(prev)
		}
		h.Write([]byte{byte(counter)})
		block := h.Sum(nil)
		out = append(out, block...)
		prev = block
	}
	return out[:size], nil
}

// KeySet contains direction-specific HIP keys derived from KEYMAT.
type KeySet struct {
	Raw                            []byte
	InitiatorToResponderEncryption []byte
	ResponderToInitiatorEncryption []byte
	InitiatorToResponderIntegrity  []byte
	ResponderToInitiatorIntegrity  []byte
}

// DeriveKeys derives the four 256-bit HIP keys from the ECDH secret.
func DeriveKeys(sharedSecret []byte, initiatorHIT, responderHIT HIT) (*KeySet, error) {
	raw, err := DeriveKeyMaterial(sharedSecret, initiatorHIT, responderHIT, 4*sha256.Size)
	if err != nil {
		return nil, err
	}
	return &KeySet{
		Raw:                            append([]byte(nil), raw...),
		InitiatorToResponderEncryption: append([]byte(nil), raw[0:32]...),
		ResponderToInitiatorEncryption: append([]byte(nil), raw[32:64]...),
		InitiatorToResponderIntegrity:  append([]byte(nil), raw[64:96]...),
		ResponderToInitiatorIntegrity:  append([]byte(nil), raw[96:128]...),
	}, nil
}

// SignECDSA hashes data with SHA-256 and returns fixed-width r || s.
func SignECDSA(priv *ecdsa.PrivateKey, data []byte, rng io.Reader) ([]byte, error) {
	if priv == nil || priv.Curve != elliptic.P256() || priv.D == nil {
		return nil, fmt.Errorf("%w: private key is not P-256", ErrBadSignature)
	}
	if rng == nil {
		rng = rand.Reader
	}
	digest := sha256.Sum256(data)
	r, s, err := ecdsa.Sign(rng, priv, digest[:])
	if err != nil {
		return nil, err
	}
	out := make([]byte, 64)
	copy(out[0:32], leftPad32(r))
	copy(out[32:64], leftPad32(s))
	return out, nil
}

// VerifyECDSA verifies a fixed-width r || s signature over data.
func VerifyECDSA(pub *ecdsa.PublicKey, data, signature []byte) bool {
	if pub == nil || pub.Curve != elliptic.P256() || len(signature) != 64 {
		return false
	}
	digest := sha256.Sum256(data)
	r := new(big.Int).SetBytes(signature[:32])
	s := new(big.Int).SetBytes(signature[32:])
	if r.Sign() <= 0 || s.Sign() <= 0 {
		return false
	}
	return ecdsa.Verify(pub, digest[:], r, s)
}

// SignatureValue encodes the HIP_SIGNATURE parameter value.
func SignatureValue(signature []byte) ([]byte, error) {
	if len(signature) != 64 {
		return nil, fmt.Errorf("%w: ECDSA signature must be r || s", ErrBadSignature)
	}
	out := make([]byte, 2+len(signature))
	binary.BigEndian.PutUint16(out[:2], HIAlgorithmECDSA)
	copy(out[2:], signature)
	return out, nil
}

// ParseSignatureValue parses a HIP_SIGNATURE parameter value.
func ParseSignatureValue(value []byte) ([]byte, error) {
	if len(value) < 3 {
		return nil, fmt.Errorf("%w: signature parameter is too short", ErrBadSignature)
	}
	alg := binary.BigEndian.Uint16(value[:2])
	if alg != HIAlgorithmECDSA {
		return nil, fmt.Errorf("%w: unsupported signature algorithm %d", ErrBadSignature, alg)
	}
	sig := append([]byte(nil), value[2:]...)
	if len(sig) != 64 {
		return nil, fmt.Errorf("%w: ECDSA signature must be 64 bytes", ErrBadSignature)
	}
	return sig, nil
}

// HMACSHA256 computes HMAC-SHA-256.
func HMACSHA256(key, data []byte) []byte {
	mac := hmac.New(sha256.New, key)
	mac.Write(data)
	return mac.Sum(nil)
}

// ErrSignatureKey is returned when a signature has no matching key.
var ErrSignatureKey = errors.New("hip: missing signature key")
