package edhoc

import (
	"crypto"
	"crypto/ecdh"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/rand"
	"crypto/sha256"
	"crypto/subtle"
	"fmt"
	"io"
)

// EDHOC_KDF implements RFC 9528 EDHOC_KDF:
// HKDF-Expand(PRK, [label, context, length], length).
func EDHOC_KDF(suite *CryptoSuite, prk []byte, label int64, context []byte, length int) ([]byte, error) {
	if suite == nil || suite.Hash == nil {
		return nil, fmt.Errorf("%w: nil cipher suite", ErrUnsupportedSuite)
	}
	if length < 0 {
		return nil, fmt.Errorf("%w: negative KDF length", ErrInvalidMessage)
	}
	info, err := EncodeCBOR(ArrayValue(
		IntValue(label),
		BytesValue(context),
		IntValue(int64(length)),
	))
	if err != nil {
		return nil, err
	}
	return hkdfExpand(suite.Hash, prk, info, length)
}

func suiteHash(suite *CryptoSuite, data ...[]byte) []byte {
	h := suite.Hash()
	for _, part := range data {
		h.Write(part)
	}
	return h.Sum(nil)
}

// ComputeTH2 implements the final RFC 9528 formula TH_2 = H(G_Y, H(message_1)).
// C_R is encrypted in message_2 and is instead bound in context_2 and TH_3.
// H(message_1) covers the complete original CBOR sequence, including the
// entire SUITES_I field.
func ComputeTH2(suite *CryptoSuite, message1, gy []byte) ([]byte, error) {
	if suite == nil || len(message1) == 0 || len(gy) == 0 {
		return nil, fmt.Errorf("%w: incomplete TH_2 input", ErrInvalidMessage)
	}
	m1Hash := suiteHash(suite, message1)
	return suiteHash(suite, encodeCBORLength(2, uint64(len(gy))), gy, encodeCBORLength(2, uint64(len(m1Hash))), m1Hash), nil
}

// ComputeTH3 implements TH_3 = H(TH_2, PLAINTEXT_2, CRED_R).
func ComputeTH3(suite *CryptoSuite, th2, plaintext2, credR []byte) ([]byte, error) {
	if suite == nil || len(th2) != suite.HashSize || len(plaintext2) == 0 || len(credR) == 0 {
		return nil, fmt.Errorf("%w: incomplete TH_3 input", ErrInvalidMessage)
	}
	return suiteHash(suite, encodeCBORLength(2, uint64(len(th2))), th2, plaintext2, credR), nil
}

// ComputeTH4 implements TH_4 = H(TH_3, PLAINTEXT_3, CRED_I).
func ComputeTH4(suite *CryptoSuite, th3, plaintext3, credI []byte) ([]byte, error) {
	if suite == nil || len(th3) != suite.HashSize || len(plaintext3) == 0 || len(credI) == 0 {
		return nil, fmt.Errorf("%w: incomplete TH_4 input", ErrInvalidMessage)
	}
	return suiteHash(suite, encodeCBORLength(2, uint64(len(th3))), th3, plaintext3, credI), nil
}

func deriveMAC(suite *CryptoSuite, prk []byte, label int64, context []byte, length int) ([]byte, error) {
	return EDHOC_KDF(suite, prk, label, context, length)
}

func signatureInput(idCred, externalAAD, mac []byte) ([]byte, error) {
	return EncodeCBOR(ArrayValue(
		TextValue("Signature1"),
		BytesValue(idCred),
		BytesValue(externalAAD),
		BytesValue(mac),
	))
}

func signCredential(rng io.Reader, suite *CryptoSuite, cred Credential, idCred, externalAAD, mac []byte) ([]byte, error) {
	msg, err := signatureInput(idCred, externalAAD, mac)
	if err != nil {
		return nil, err
	}
	if rng == nil {
		rng = rand.Reader
	}
	if suite.Signature != nil {
		return suite.Signature.Sign(rng, cred.PrivateKey, msg)
	}
	switch suite.SignatureAlg {
	case SigEd25519:
		switch key := cred.PrivateKey.(type) {
		case ed25519.PrivateKey:
			return ed25519.Sign(key, msg), nil
		case crypto.Signer:
			return key.Sign(rng, msg, crypto.Hash(0))
		default:
			return nil, fmt.Errorf("%w: credential is not an Ed25519 signing key", ErrAuthentication)
		}
	case SigES256:
		digest := sha256.Sum256(msg)
		switch key := cred.PrivateKey.(type) {
		case *ecdsa.PrivateKey:
			return ecdsa.SignASN1(rng, key, digest[:])
		case crypto.Signer:
			return key.Sign(rng, digest[:], crypto.SHA256)
		default:
			return nil, fmt.Errorf("%w: credential is not an ES256 signing key", ErrAuthentication)
		}
	default:
		return nil, fmt.Errorf("%w: unsupported signature algorithm", ErrUnsupportedSuite)
	}
}

func verifyCredentialSignature(suite *CryptoSuite, cred Credential, idCred, externalAAD, mac, signature []byte) error {
	msg, err := signatureInput(idCred, externalAAD, mac)
	if err != nil {
		return err
	}
	if suite.Signature != nil {
		if err := suite.Signature.Verify(cred.PublicKey, msg, signature); err != nil {
			return fmt.Errorf("%w: %v", ErrAuthentication, err)
		}
		return nil
	}
	switch suite.SignatureAlg {
	case SigEd25519:
		pub, ok := cred.PublicKey.(ed25519.PublicKey)
		if !ok {
			return fmt.Errorf("%w: credential is not an Ed25519 public key", ErrAuthentication)
		}
		if !ed25519.Verify(pub, msg, signature) {
			return fmt.Errorf("%w: invalid Ed25519 signature", ErrAuthentication)
		}
	case SigES256:
		pub, ok := cred.PublicKey.(*ecdsa.PublicKey)
		if !ok {
			return fmt.Errorf("%w: credential is not an ES256 public key", ErrAuthentication)
		}
		digest := sha256.Sum256(msg)
		if !ecdsa.VerifyASN1(pub, digest[:], signature) {
			return fmt.Errorf("%w: invalid ES256 signature", ErrAuthentication)
		}
	default:
		return fmt.Errorf("%w: unsupported signature algorithm", ErrUnsupportedSuite)
	}
	return nil
}

func verifyMAC(expected, received []byte) error {
	if len(expected) != len(received) || subtle.ConstantTimeCompare(expected, received) != 1 {
		return fmt.Errorf("%w: MAC mismatch", ErrTranscriptMismatch)
	}
	return nil
}

func parseECDHPublic(suite *CryptoSuite, raw []byte) (*ecdh.PublicKey, error) {
	if suite == nil || suite.Curve == nil {
		return nil, fmt.Errorf("%w: suite has no curve", ErrUnsupportedSuite)
	}
	allZero := true
	for _, b := range raw {
		if b != 0 {
			allZero = false
			break
		}
	}
	if allZero {
		return nil, fmt.Errorf("%w: all-zero ephemeral public key", ErrAuthentication)
	}
	pub, err := suite.Curve.NewPublicKey(raw)
	if err != nil {
		return nil, fmt.Errorf("%w: invalid ephemeral public key", ErrAuthentication)
	}
	return pub, nil
}

func ecdhShared(priv *ecdh.PrivateKey, pub *ecdh.PublicKey) ([]byte, error) {
	if priv == nil || pub == nil {
		return nil, fmt.Errorf("%w: missing ECDH key", ErrAuthentication)
	}
	shared, err := priv.ECDH(pub)
	if err != nil {
		return nil, fmt.Errorf("%w: ECDH failed", ErrAuthentication)
	}
	return shared, nil
}

func randomConnectionID(rng io.Reader, avoid ConnectionID) (ConnectionID, error) {
	if rng == nil {
		rng = rand.Reader
	}
	var b [1]byte
	for attempt := 0; attempt < 64; attempt++ {
		if _, err := io.ReadFull(rng, b[:]); err != nil {
			return ConnectionID{}, fmt.Errorf("edhoc: random connection identifier: %w", err)
		}
		// RFC 9528 permits -24..23 for integer CIDs.
		id := int64(b[0]%48) - 24
		candidate := NewIntConnectionID(id)
		if !candidate.Equal(avoid) {
			return candidate, nil
		}
	}
	return ConnectionID{}, fmt.Errorf("%w: unable to choose a non-conflicting connection identifier", ErrConnectionIDCollision)
}

func methodUsesSignature(method int, side string) (bool, error) {
	if method < 0 || method > 3 {
		return false, fmt.Errorf("%w: method %d", ErrUnsupportedMethod, method)
	}
	switch side {
	case "initiator":
		return method == 0 || method == 1, nil
	case "responder":
		return method == 0 || method == 2, nil
	default:
		return false, fmt.Errorf("%w: invalid side", ErrInvalidMessage)
	}
}

func authMACLength(suite *CryptoSuite, signature bool) int {
	if signature {
		return suite.HashSize
	}
	return suite.MACLength
}
