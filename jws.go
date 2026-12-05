package stirshaken

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/sha256"
	"errors"
	"fmt"
	"math/big"
)

// ES256SignatureSize is the fixed RFC 7515 ES256 signature length: 32 bytes
// for R plus 32 bytes for S (P-256).
const ES256SignatureSize = 64

// VerifyES256 verifies an ES256 JWS signature. The signature must be the
// fixed-length concatenation R || S of two big-endian P-256 integers (the
// JWS encoding, NOT the ASN.1 DER encoding used by crypto/ecdsa.VerifyASN1).
// signingInput is the RFC 7515 signing input
// BASE64URL(header) || '.' || BASE64URL(payload).
func VerifyES256(pub *ecdsa.PublicKey, signingInput, signature []byte) error {
	if pub == nil {
		return fmt.Errorf("%w: nil public key", ErrSignatureInvalid)
	}
	if pub.Curve != elliptic.P256() {
		return fmt.Errorf("%w: only P-256 (ES256) keys are supported, got curve %v", ErrSignatureInvalid, pub.Curve)
	}
	if len(signature) != ES256SignatureSize {
		return fmt.Errorf("%w: ES256 signature must be %d bytes R||S, got %d", ErrSignatureInvalid, ES256SignatureSize, len(signature))
	}

	r := new(big.Int).SetBytes(signature[:32])
	s := new(big.Int).SetBytes(signature[32:])

	digest := sha256.Sum256(signingInput)
	if !ecdsa.Verify(pub, digest[:], r, s) {
		return ErrSignatureInvalid
	}
	return nil
}

// SignES256Raw signs signingInput with key and returns the JWS fixed-length
// R||S signature encoding. It is provided for signers and tests.
func SignES256Raw(key *ecdsa.PrivateKey, signingInput []byte) ([]byte, error) {
	if key == nil || key.PublicKey.Curve != elliptic.P256() {
		return nil, errors.New("stirshaken: ES256 signing requires a P-256 ECDSA private key")
	}
	digest := sha256.Sum256(signingInput)
	r, s, err := ecdsa.Sign(rand.Reader, key, digest[:])
	if err != nil {
		return nil, fmt.Errorf("stirshaken: ecdsa sign: %w", err)
	}
	sig := make([]byte, ES256SignatureSize)
	rb := r.Bytes()
	sb := s.Bytes()
	if len(rb) > 32 || len(sb) > 32 {
		return nil, errors.New("stirshaken: ECDSA signature component too large for P-256")
	}
	copy(sig[32-len(rb):32], rb)
	copy(sig[64-len(sb):64], sb)
	return sig, nil
}

// SignJWSCompact builds a full JWS Compact Serialization from already-encoded
// header and payload bytes using ES256. headerJSON and payload are the exact
// JSON bytes; the returned token is headerB64.payloadB64.sigB64.
func SignJWSCompact(key *ecdsa.PrivateKey, headerJSON, payload []byte) (string, error) {
	headerB64 := base64URLEncode(headerJSON)
	payloadB64 := base64URLEncode(payload)
	signingInput := []byte(headerB64 + "." + payloadB64)
	sig, err := SignES256Raw(key, signingInput)
	if err != nil {
		return "", err
	}
	return headerB64 + "." + payloadB64 + "." + base64URLEncode(sig), nil
}

// SignCompactDetachedJWS builds the task Compact Form token
// "<headerB64>..<sigB64>" for a payload whose bytes were signed but omitted
// from the wire. The caller supplies the canonical payload bytes (typically
// ReconstructCompactPayload output).
func SignCompactDetachedJWS(key *ecdsa.PrivateKey, headerJSON, payload []byte) (string, error) {
	headerB64 := base64URLEncode(headerJSON)
	payloadB64 := base64URLEncode(payload)
	signingInput := []byte(headerB64 + "." + payloadB64)
	sig, err := SignES256Raw(key, signingInput)
	if err != nil {
		return "", err
	}
	return headerB64 + ".." + base64URLEncode(sig), nil
}
