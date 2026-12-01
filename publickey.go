package openpgp

import (
	"bytes"
	"crypto/dsa"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"encoding/binary"
	"fmt"
	"math/big"
	"time"
)

// PublicKey is a parsed OpenPGP Public-Key (tag 6) or Public-Subkey (tag 14)
// packet.
type PublicKey struct {
	Packet      Packet
	Version     uint8
	Created     time.Time
	Algorithm   PublicKeyAlgorithm
	Fingerprint []byte
	KeyID       []byte
	Material    []byte

	RSA     *rsa.PublicKey
	DSA     *dsa.PublicKey
	ECDSA   *ecdsa.PublicKey
	Ed25519 []byte
	Ed448   []byte
	X25519  []byte
	X448    []byte
}

// RSAKey returns the RSA public key, if present.
func (k *PublicKey) RSAKey() *rsa.PublicKey {
	if k == nil || k.RSA == nil {
		return nil
	}
	return &rsa.PublicKey{N: new(big.Int).Set(k.RSA.N), E: k.RSA.E}
}

// ParsePublicKey parses tag 6 or tag 14 public-key material.
func ParsePublicKey(p Packet) (*PublicKey, error) {
	if p.Tag != TagPublicKey && p.Tag != TagPublicSubkey {
		return nil, fmt.Errorf("%w: got tag %d", ErrInvalidPublicKey, p.Tag)
	}
	key, err := parsePublicKeyBody(p.Body)
	if err != nil {
		return nil, err
	}
	key.Packet = p
	return key, nil
}

func parsePublicKeyBody(body []byte) (*PublicKey, error) {
	if len(body) < 6 {
		return nil, fmt.Errorf("%w: too short", ErrInvalidPublicKey)
	}
	key := &PublicKey{
		Version:   body[0],
		Created:   time.Unix(int64(binary.BigEndian.Uint32(body[1:5])), 0).UTC(),
		Algorithm: PublicKeyAlgorithm(body[5]),
	}
	if key.Version != 4 && key.Version != 6 {
		return nil, fmt.Errorf("%w: version %d", ErrInvalidPublicKey, key.Version)
	}

	var material []byte
	if key.Version == 4 {
		material = body[6:]
	} else {
		if len(body) < 10 {
			return nil, fmt.Errorf("%w: v6 key too short", ErrInvalidPublicKey)
		}
		n := uint64(binary.BigEndian.Uint32(body[6:10]))
		if n > uint64(len(body)-10) {
			return nil, fmt.Errorf("%w: v6 key material truncated", ErrTruncated)
		}
		if n != uint64(len(body)-10) {
			return nil, fmt.Errorf("%w: v6 key material has trailing data", ErrInvalidPublicKey)
		}
		material = body[10:]
	}
	key.Material = append([]byte(nil), material...)
	if err := key.parseMaterial(material); err != nil {
		return nil, err
	}
	fp, err := keyFingerprint(key.Version, body)
	if err != nil {
		return nil, err
	}
	key.Fingerprint = fp
	if key.Version == 6 {
		key.KeyID = append([]byte(nil), fp[:8]...)
	} else {
		key.KeyID = append([]byte(nil), fp[len(fp)-8:]...)
	}
	return key, nil
}

func keyFingerprint(version uint8, body []byte) ([]byte, error) {
	switch version {
	case 4:
		if len(body) > 0xffff {
			return nil, fmt.Errorf("%w: v4 key body too large", ErrInvalidPublicKey)
		}
		h := sha1.New()
		h.Write([]byte{0x99, byte(len(body) >> 8), byte(len(body))})
		h.Write(body)
		return h.Sum(nil), nil
	case 6:
		h := sha256.New()
		var prefix [5]byte
		prefix[0] = 0x9b
		binary.BigEndian.PutUint32(prefix[1:], uint32(len(body)))
		h.Write(prefix[:])
		h.Write(body)
		return h.Sum(nil), nil
	default:
		return nil, fmt.Errorf("%w: version %d", ErrInvalidPublicKey, version)
	}
}

func (k *PublicKey) parseMaterial(data []byte) error {
	switch k.Algorithm {
	case PubKeyRSAEncryptOrSign, PubKeyRSAEncryptOnly, PubKeyRSASignOnly:
		n, rest, err := readKeyMPI(data)
		if err != nil {
			return err
		}
		e, rest, err := readKeyMPI(rest)
		if err != nil {
			return err
		}
		if len(rest) != 0 {
			return fmt.Errorf("%w: trailing RSA key data", ErrInvalidPublicKey)
		}
		exp := new(big.Int).SetBytes(e.Bytes)
		if !exp.IsInt64() || exp.Sign() <= 0 || exp.Int64() > int64(maxInt()) {
			return fmt.Errorf("%w: invalid RSA exponent", ErrInvalidPublicKey)
		}
		k.RSA = &rsa.PublicKey{N: new(big.Int).SetBytes(n.Bytes), E: int(exp.Int64())}
	case PubKeyDSA:
		p, rest, err := readKeyMPI(data)
		if err != nil {
			return err
		}
		q, rest, err := readKeyMPI(rest)
		if err != nil {
			return err
		}
		g, rest, err := readKeyMPI(rest)
		if err != nil {
			return err
		}
		y, rest, err := readKeyMPI(rest)
		if err != nil {
			return err
		}
		if len(rest) != 0 {
			return fmt.Errorf("%w: trailing DSA key data", ErrInvalidPublicKey)
		}
		k.DSA = &dsa.PublicKey{
			Parameters: dsa.Parameters{
				P: new(big.Int).SetBytes(p.Bytes),
				Q: new(big.Int).SetBytes(q.Bytes),
				G: new(big.Int).SetBytes(g.Bytes),
			},
			Y: new(big.Int).SetBytes(y.Bytes),
		}
	case PubKeyElgamalEncrypt, PubKeyElgamalSign:
		if _, rest, err := readKeyMPI(data); err != nil {
			return err
		} else {
			_, rest, err = readKeyMPI(rest)
			if err != nil {
				return err
			}
			_, rest, err = readKeyMPI(rest)
			if err != nil {
				return err
			}
			if len(rest) != 0 {
				return fmt.Errorf("%w: trailing Elgamal key data", ErrInvalidPublicKey)
			}
		}
	case PubKeyECDSA, PubKeyECDH, PubKeyEdDSALegacy:
		if len(data) == 0 {
			return fmt.Errorf("%w: missing curve OID", ErrInvalidPublicKey)
		}
		oidLen := int(data[0])
		if oidLen == 0 || len(data) < 1+oidLen {
			return fmt.Errorf("%w: truncated curve OID", ErrInvalidPublicKey)
		}
		oid := data[1 : 1+oidLen]
		point, rest, err := readKeyMPI(data[1+oidLen:])
		if err != nil {
			return err
		}
		switch k.Algorithm {
		case PubKeyECDSA:
			curve, err := curveForOID(oid)
			if err != nil {
				return err
			}
			x, y := elliptic.Unmarshal(curve, point.Bytes)
			if x == nil || y == nil {
				return fmt.Errorf("%w: invalid ECDSA point", ErrInvalidPublicKey)
			}
			k.ECDSA = &ecdsa.PublicKey{Curve: curve, X: x, Y: y}
			if len(rest) != 0 {
				return fmt.Errorf("%w: trailing ECDSA key data", ErrInvalidPublicKey)
			}
		case PubKeyEdDSALegacy:
			if isEd25519OID(oid) {
				raw := point.Bytes
				if len(raw) == 33 && raw[0] == 0x40 {
					raw = raw[1:]
				}
				if len(raw) != 32 {
					return fmt.Errorf("%w: invalid Ed25519 legacy key", ErrInvalidPublicKey)
				}
				k.Ed25519 = append([]byte(nil), raw...)
			} else if isEd448OID(oid) {
				raw := point.Bytes
				if len(raw) == 58 && raw[0] == 0x40 {
					raw = raw[1:]
				}
				if len(raw) != 57 {
					return fmt.Errorf("%w: invalid Ed448 legacy key", ErrInvalidPublicKey)
				}
				k.Ed448 = append([]byte(nil), raw...)
			} else {
				return fmt.Errorf("%w: unsupported EdDSA OID", ErrUnsupportedPublicKeyAlgorithm)
			}
			if len(rest) != 0 {
				return fmt.Errorf("%w: trailing EdDSA key data", ErrInvalidPublicKey)
			}
		case PubKeyECDH:
			// The KDF parameters are length-prefixed and do not affect the
			// fingerprint or the subkey binding signature.
			if len(rest) != 0 {
				kdfLen := int(rest[0])
				if len(rest) < 1+kdfLen {
					return fmt.Errorf("%w: truncated ECDH KDF parameters", ErrInvalidPublicKey)
				}
				if len(rest) != 1+kdfLen {
					return fmt.Errorf("%w: trailing ECDH key data", ErrInvalidPublicKey)
				}
			}
		}
	case PubKeyX25519:
		if len(data) != 32 {
			return fmt.Errorf("%w: X25519 key length %d", ErrInvalidPublicKey, len(data))
		}
		k.X25519 = append([]byte(nil), data...)
	case PubKeyX448:
		if len(data) != 56 {
			return fmt.Errorf("%w: X448 key length %d", ErrInvalidPublicKey, len(data))
		}
		k.X448 = append([]byte(nil), data...)
	case PubKeyEd25519:
		if len(data) != 32 {
			return fmt.Errorf("%w: Ed25519 key length %d", ErrInvalidPublicKey, len(data))
		}
		k.Ed25519 = append([]byte(nil), data...)
	case PubKeyEd448:
		if len(data) != 57 {
			return fmt.Errorf("%w: Ed448 key length %d", ErrInvalidPublicKey, len(data))
		}
		k.Ed448 = append([]byte(nil), data...)
	default:
		return fmt.Errorf("%w: %d", ErrUnsupportedPublicKeyAlgorithm, k.Algorithm)
	}
	return nil
}

func readKeyMPI(data []byte) (MPI, []byte, error) {
	if len(data) < 2 {
		return MPI{}, nil, fmt.Errorf("%w: MPI length truncated", ErrInvalidPublicKey)
	}
	bits := binary.BigEndian.Uint16(data[:2])
	n := (int(bits) + 7) / 8
	if len(data) < 2+n {
		return MPI{}, nil, fmt.Errorf("%w: MPI body truncated", ErrTruncated)
	}
	return MPI{Bits: bits, Bytes: append([]byte(nil), data[2:2+n]...)}, data[2+n:], nil
}

func curveForOID(oid []byte) (elliptic.Curve, error) {
	switch {
	case bytes.Equal(oid, []byte{0x2a, 0x86, 0x48, 0xce, 0x3d, 0x03, 0x01, 0x07}):
		return elliptic.P256(), nil
	case bytes.Equal(oid, []byte{0x2b, 0x81, 0x04, 0x00, 0x22}):
		return elliptic.P384(), nil
	case bytes.Equal(oid, []byte{0x2b, 0x81, 0x04, 0x00, 0x23}):
		return elliptic.P521(), nil
	default:
		return nil, fmt.Errorf("%w: unsupported elliptic curve OID", ErrUnsupportedPublicKeyAlgorithm)
	}
}

func isEd25519OID(oid []byte) bool {
	return bytes.Equal(oid, []byte{0x2b, 0x06, 0x01, 0x04, 0x01, 0xda, 0x47, 0x0f, 0x01})
}

func isEd448OID(oid []byte) bool {
	return bytes.Equal(oid, []byte{0x2b, 0x65, 0x71})
}

// SignedKeyBindingData returns the exact packet framing hashed by a subkey
// binding signature (type 0x18) and a primary-key binding signature (0x19).
func SignedKeyBindingData(primary, subkey Packet) ([]byte, error) {
	if primary.Tag != TagPublicKey {
		return nil, fmt.Errorf("%w: primary tag %d", ErrInvalidPublicKey, primary.Tag)
	}
	if subkey.Tag != TagPublicSubkey {
		return nil, fmt.Errorf("%w: subkey tag %d", ErrInvalidPublicKey, subkey.Tag)
	}
	a, err := packetSignatureFraming(primary)
	if err != nil {
		return nil, err
	}
	b, err := packetSignatureFraming(subkey)
	if err != nil {
		return nil, err
	}
	return append(a, b...), nil
}

// SignedDirectKeyData returns the framing hashed by a direct-key signature.
func SignedDirectKeyData(primary Packet) ([]byte, error) {
	if primary.Tag != TagPublicKey {
		return nil, fmt.Errorf("%w: primary tag %d", ErrInvalidPublicKey, primary.Tag)
	}
	return packetSignatureFraming(primary)
}

// SignedUserIDData returns the framing hashed by a certification signature.
func SignedUserIDData(primary, userID Packet) ([]byte, error) {
	if primary.Tag != TagPublicKey {
		return nil, fmt.Errorf("%w: primary tag %d", ErrInvalidPublicKey, primary.Tag)
	}
	if userID.Tag != TagUserID {
		return nil, fmt.Errorf("%w: user ID tag %d", ErrInvalidPublicKey, userID.Tag)
	}
	a, err := packetSignatureFraming(primary)
	if err != nil {
		return nil, err
	}
	out := append(a, 0xb4)
	var n [4]byte
	binary.BigEndian.PutUint32(n[:], uint32(len(userID.Body)))
	out = append(out, n[:]...)
	out = append(out, userID.Body...)
	return out, nil
}

func packetSignatureFraming(p Packet) ([]byte, error) {
	if len(p.Body) == 0 {
		return nil, ErrInvalidPacket
	}
	switch p.Body[0] {
	case 4:
		if len(p.Body) > 0xffff {
			return nil, ErrInvalidPublicKey
		}
		out := []byte{0x99, byte(len(p.Body) >> 8), byte(len(p.Body))}
		return append(out, p.Body...), nil
	case 6:
		out := []byte{0x9b}
		var n [4]byte
		binary.BigEndian.PutUint32(n[:], uint32(len(p.Body)))
		out = append(out, n[:]...)
		return append(out, p.Body...), nil
	default:
		return nil, fmt.Errorf("%w: key version %d", ErrInvalidPublicKey, p.Body[0])
	}
}

// ValidateSubkeyBinding verifies that the subkey binding signature was made
// by primary and that every signing-capable subkey carries a valid embedded
// primary-key binding signature (type 0x19) made by subkey.
func ValidateSubkeyBinding(primary, subkey Packet, binding Packet) error {
	return ValidateSubkeyBindingAt(primary, subkey, binding, time.Now())
}

// ValidatePublicKeyBinding is an alias for ValidateSubkeyBinding.
func ValidatePublicKeyBinding(primary, subkey, binding Packet) error {
	return ValidateSubkeyBinding(primary, subkey, binding)
}

// ValidateSubkeyBindingAt is ValidateSubkeyBinding with an explicit validation
// time for deterministic tests and offline artifact verification.
func ValidateSubkeyBindingAt(primaryPacket, subkeyPacket, bindingPacket Packet, now time.Time) error {
	primary, err := ParsePublicKey(primaryPacket)
	if err != nil {
		return err
	}
	subkey, err := ParsePublicKey(subkeyPacket)
	if err != nil {
		return err
	}
	binding, err := ParseSignaturePacket(bindingPacket)
	if err != nil {
		return err
	}
	return validateSubkeyBinding(primary, subkey, binding, now)
}

// ValidateSubkeyBinding verifies a parsed subkey against a parsed binding
// signature using the current time.
func (k *PublicKey) ValidateSubkeyBinding(subkey *PublicKey, binding *Signature) error {
	return validateSubkeyBinding(k, subkey, binding, time.Now())
}

// ValidateSubkeyBindingAt is the deterministic-time variant of
// PublicKey.ValidateSubkeyBinding.
func (k *PublicKey) ValidateSubkeyBindingAt(subkey *PublicKey, binding *Signature, now time.Time) error {
	return validateSubkeyBinding(k, subkey, binding, now)
}

func validateSubkeyBinding(primary, subkey *PublicKey, binding *Signature, now time.Time) error {
	if primary == nil || subkey == nil || binding == nil {
		return ErrInvalidSignature
	}
	if binding.Type != SigTypeSubkeyBinding {
		return ErrNotSubkeyBinding
	}
	if err := binding.TrustValid(); err != nil {
		return err
	}
	if binding.IssuerFingerprint != nil &&
		!bytes.Equal(binding.IssuerFingerprint.Fingerprint, primary.Fingerprint) {
		return ErrIssuerMismatch
	}

	signed, err := SignedKeyBindingData(primary.Packet, subkey.Packet)
	if err != nil {
		return err
	}

	var embedded []Signature
	if binding.KeyFlagsSet && binding.KeyFlags.CanSign() {
		for _, sig := range binding.EmbeddedSignatures {
			if sig.Type == SigTypePrimaryKeyBinding {
				embedded = append(embedded, sig)
			}
		}
		if len(embedded) == 0 {
			return ErrMissingPrimaryKeyBinding
		}
	}

	if err := checkSignatureExpiration(binding, now); err != nil {
		return err
	}
	if binding.KeyExpiration != 0 {
		expiry := subkey.Created.Add(time.Duration(binding.KeyExpiration) * time.Second)
		if !now.Before(expiry) {
			return fmt.Errorf("%w: subkey expired at %s", ErrKeyExpired, expiry.UTC().Format(time.RFC3339))
		}
	}

	if err := binding.Verify(signed, primary); err != nil {
		return err
	}

	if binding.KeyFlagsSet && binding.KeyFlags.CanSign() {
		valid := false
		var lastErr error
		for i := range embedded {
			back := &embedded[i]
			if err := back.TrustValid(); err != nil {
				lastErr = err
				continue
			}
			if back.IssuerFingerprint != nil &&
				!bytes.Equal(back.IssuerFingerprint.Fingerprint, subkey.Fingerprint) {
				lastErr = ErrIssuerMismatch
				continue
			}
			if err := checkSignatureExpiration(back, now); err != nil {
				lastErr = err
				continue
			}
			if err := back.Verify(signed, subkey); err != nil {
				lastErr = err
				continue
			}
			valid = true
			break
		}
		if !valid {
			if lastErr == nil {
				lastErr = ErrInvalidPrimaryKeyBinding
			}
			return fmt.Errorf("%w: %v", ErrInvalidPrimaryKeyBinding, lastErr)
		}
	}
	return nil
}

func checkSignatureExpiration(sig *Signature, now time.Time) error {
	if sig.SignatureExpiration == 0 || sig.CreationTime == nil {
		return nil
	}
	expiry := sig.CreationTime.Add(time.Duration(sig.SignatureExpiration) * time.Second)
	if !now.Before(expiry) {
		return fmt.Errorf("%w: signature expired at %s", ErrKeyExpired, expiry.UTC().Format(time.RFC3339))
	}
	return nil
}

// DirectKeySigningData is an alias that reads naturally at call sites.
func DirectKeySigningData(primary Packet) ([]byte, error) {
	return SignedDirectKeyData(primary)
}
