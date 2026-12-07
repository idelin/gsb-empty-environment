package skverify

import (
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/sha256"
	"encoding/base64"
	"encoding/binary"
	"encoding/hex"
	"fmt"
	"math/big"
)

// SignedChallengeData reconstructs the exact byte string signed by the
// hardware key per PROTOCOL.u2f:
//
//	SHA256(application) || flags || uint32 big-endian(counter) || SHA256(message)
//
// The returned slice is exactly ChallengeDataSize (69) bytes.
func SignedChallengeData(application string, flags byte, counter uint32, message []byte) []byte {
	applicationHash := sha256.Sum256([]byte(application))
	messageHash := sha256.Sum256(message)

	data := make([]byte, 0, ChallengeDataSize)
	data = append(data, applicationHash[:]...)
	data = append(data, flags)

	var counterBytes [4]byte
	binary.BigEndian.PutUint32(counterBytes[:], counter)
	data = append(data, counterBytes[:]...)

	data = append(data, messageHash[:]...)
	return data
}

// KeyID returns a stable identifier for the key derived from its canonical
// SSH public key blob: the lowercase hex SHA-256 of MarshalSSH output.
// It is used as the CounterStore key so each physical key tracks its own
// counter.
func (k *PublicKey) KeyID() (string, error) {
	blob, err := k.MarshalSSH()
	if err != nil {
		return "", err
	}
	digest := sha256.Sum256(blob)
	return hex.EncodeToString(digest[:]), nil
}

// FingerprintSHA256 returns the OpenSSH-style fingerprint
// ("SHA256:" + unpadded base64 of SHA-256 of the canonical public blob).
func (k *PublicKey) FingerprintSHA256() (string, error) {
	blob, err := k.MarshalSSH()
	if err != nil {
		return "", err
	}
	digest := sha256.Sum256(blob)
	return "SHA256:" + base64.RawStdEncoding.EncodeToString(digest[:]), nil
}

// VerifySignature reconstructs the PROTOCOL.u2f challenge data from the
// public key application and the frame flags/counter/message, then verifies
// the inner signature with the Go standard library.
//
// It performs no policy or counter checks; use Policy.Verify for the full
// bastion policy flow. It returns nil only when the frame type matches the
// key and the signature is valid.
func VerifySignature(key *PublicKey, frame *SignatureFrame, message []byte) error {
	if key == nil {
		return fmt.Errorf("%w: nil public key", ErrInvalidArgument)
	}
	if frame == nil {
		return fmt.Errorf("%w: nil signature frame", ErrInvalidArgument)
	}
	if key.Type != frame.Type {
		return fmt.Errorf("%w: public key %q vs frame %q",
			ErrKeyTypeMismatch, key.Type, frame.Type)
	}

	challenge := SignedChallengeData(key.Application, frame.Flags, frame.Counter, message)

	switch key.Type {
	case TypeSKEd25519:
		return verifyEd25519(key, frame, challenge)

	case TypeSKECDSA:
		return verifyECDSAP256(key, frame, challenge)

	default:
		return fmt.Errorf("%w: %q", ErrUnknownKeyType, key.Type)
	}
}

func verifyEd25519(key *PublicKey, frame *SignatureFrame, challenge []byte) error {
	if len(key.Ed25519) != ed25519PublicKeySize {
		return fmt.Errorf("%w: ed25519 public key must be %d bytes, got %d",
			ErrInvalidKey, ed25519PublicKeySize, len(key.Ed25519))
	}
	signature, err := DecodeEd25519Inner(frame.InnerSignature)
	if err != nil {
		return err
	}
	public := ed25519.PublicKey(key.Ed25519)
	if !ed25519.Verify(public, challenge, signature) {
		return fmt.Errorf("%w: ed25519 over SHA256(application)||flags||counter||SHA256(message)",
			ErrSignatureInvalid)
	}
	return nil
}

func verifyECDSAP256(key *PublicKey, frame *SignatureFrame, challenge []byte) error {
	if key.Curve != CurveNISTP256 {
		return fmt.Errorf("%w: unsupported curve %q", ErrInvalidKey, key.Curve)
	}
	if err := validateP256Point(key.Point); err != nil {
		return err
	}
	r, s, err := DecodeECDSAInner(frame.InnerSignature)
	if err != nil {
		return err
	}

	curve := elliptic.P256()
	curveOrder := curve.Params().N
	if r.Cmp(curveOrder) >= 0 || s.Cmp(curveOrder) >= 0 {
		return fmt.Errorf("%w: r/s out of P-256 order range", ErrInvalidSignature)
	}

	x := new(big.Int).SetBytes(key.Point[1 : 1+p256CoordinateSize])
	y := new(big.Int).SetBytes(key.Point[1+p256CoordinateSize:])
	publicKey := &ecdsa.PublicKey{Curve: curve, X: x, Y: y}

	// The hardware signs the 69-byte authenticator data; ECDSA/P-256
	// verification consumes its SHA-256 digest.
	digest := sha256.Sum256(challenge)
	if !ecdsa.Verify(publicKey, digest[:], r, s) {
		return fmt.Errorf("%w: ecdsa-sha2-nistp256 over reconstructed U2F data",
			ErrSignatureInvalid)
	}
	return nil
}
