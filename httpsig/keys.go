package httpsig

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/hmac"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"fmt"
)

// Algorithm identifiers from the RFC 9421 HTTP Signature Algorithms
// registry (section 3.3).
const (
	AlgHMACSHA256      Algorithm = "hmac-sha256"
	AlgRSAV15SHA256    Algorithm = "rsa-v1_5-sha256"
	AlgRSAPSSSHA512    Algorithm = "rsa-pss-sha512"
	AlgECDSAP256SHA256 Algorithm = "ecdsa-p256-sha256"
	AlgECDSAP384SHA384 Algorithm = "ecdsa-p384-sha384"
	AlgEd25519         Algorithm = "ed25519"
)

// Algorithm is the canonical RFC 9421 algorithm token carried in the
// Signature-Input "alg" parameter and bound to a directory key.
type Algorithm string

// RegisteredAlgorithms returns the six algorithms defined by RFC 9421.
func RegisteredAlgorithms() []Algorithm {
	return []Algorithm{
		AlgHMACSHA256,
		AlgRSAV15SHA256,
		AlgRSAPSSSHA512,
		AlgECDSAP256SHA256,
		AlgECDSAP384SHA384,
		AlgEd25519,
	}
}

func algorithmAllowed(alg Algorithm, allowlist []Algorithm) bool {
	for _, allowed := range allowlist {
		if allowed == alg {
			return true
		}
	}
	return false
}

// KeyEntry is one record in the caller key directory. Alg is the only
// algorithm this key is authorised for; the verifier requires the
// Signature-Input "alg" parameter to equal it exactly, which prevents
// algorithm confusion and downgrade attacks at the directory boundary.
//
// Key holds the verification material understood by the Verify callback:
// a []byte shared secret for hmac-sha256, *rsa.PublicKey for the RSA
// algorithms, *ecdsa.PublicKey for the ECDSA algorithms or
// ed25519.PublicKey for ed25519. A custom callback may accept any type.
type KeyEntry struct {
	KeyID string
	Alg   Algorithm
	Key   any
}

// KeyLookup resolves a keyid against the caller-provided key directory.
// Returning an error (preferably wrapping ErrUnknownKey) rejects the
// signature as an unknown key.
type KeyLookup func(keyID string) (KeyEntry, error)

// KeyDirectory is an in-memory KeyLookup backed by a map. It is the
// simplest caller-provided key directory; gateways with a KMS, JWKS or
// remote directory can supply their own KeyLookup instead.
type KeyDirectory map[string]KeyEntry

// Lookup implements KeyLookup.
func (d KeyDirectory) Lookup(keyID string) (KeyEntry, error) {
	entry, ok := d[keyID]
	if !ok {
		return KeyEntry{}, fmt.Errorf("%w: %q", ErrUnknownKey, keyID)
	}
	return entry, nil
}

// VerifyFunc is the caller-supplied signature verification callback. It
// receives the algorithm declared and bound by the directory, the
// resolved key entry, the reconstructed signature base and the raw
// signature bytes from the Signature header. It must return nil only when
// the signature is valid.
type VerifyFunc func(alg Algorithm, entry KeyEntry, base, signature []byte) error

// SignFunc is the counterpart signing callback used by the optional
// SignMessage helper (and by tests/fixtures).
type SignFunc func(alg Algorithm, key any, base []byte) ([]byte, error)

// StdlibVerify is the default VerifyFunc: it implements the six RFC 9421
// registered algorithms using only the Go standard library and enforces
// the expected key type for each algorithm (defense in depth against
// algorithm/key-type confusion).
func StdlibVerify(alg Algorithm, entry KeyEntry, base, signature []byte) error {
	switch alg {
	case AlgHMACSHA256:
		secret, ok := entry.Key.([]byte)
		if !ok {
			return fmt.Errorf("%w: hmac-sha256 requires a []byte shared secret, got %T", ErrKeyBinding, entry.Key)
		}
		mac := hmac.New(sha256.New, secret)
		_, _ = mac.Write(base)
		expected := mac.Sum(nil)
		if !hmac.Equal(expected, signature) {
			return ErrSignature
		}
		return nil

	case AlgEd25519:
		publicKey, ok := entry.Key.(ed25519.PublicKey)
		if !ok || len(publicKey) != ed25519.PublicKeySize {
			return fmt.Errorf("%w: ed25519 requires ed25519.PublicKey, got %T", ErrKeyBinding, entry.Key)
		}
		if !ed25519.Verify(publicKey, base, signature) {
			return ErrSignature
		}
		return nil

	case AlgECDSAP256SHA256:
		publicKey, ok := entry.Key.(*ecdsa.PublicKey)
		if !ok || publicKey.Curve == nil || publicKey.Curve.Params().Name != "P-256" {
			return fmt.Errorf("%w: ecdsa-p256-sha256 requires *ecdsa.PublicKey on P-256, got %T", ErrKeyBinding, entry.Key)
		}
		digest := sha256.Sum256(base)
		if !ecdsa.VerifyASN1(publicKey, digest[:], signature) {
			return ErrSignature
		}
		return nil

	case AlgECDSAP384SHA384:
		publicKey, ok := entry.Key.(*ecdsa.PublicKey)
		if !ok || publicKey.Curve == nil || publicKey.Curve.Params().Name != "P-384" {
			return fmt.Errorf("%w: ecdsa-p384-sha384 requires *ecdsa.PublicKey on P-384, got %T", ErrKeyBinding, entry.Key)
		}
		digest := sha512.Sum384(base)
		if !ecdsa.VerifyASN1(publicKey, digest[:], signature) {
			return ErrSignature
		}
		return nil

	case AlgRSAV15SHA256:
		publicKey, ok := entry.Key.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("%w: rsa-v1_5-sha256 requires *rsa.PublicKey, got %T", ErrKeyBinding, entry.Key)
		}
		digest := sha256.Sum256(base)
		if err := rsa.VerifyPKCS1v15(publicKey, crypto.SHA256, digest[:], signature); err != nil {
			return fmt.Errorf("%w: rsa pkcs1v15 verification: %v", ErrSignature, err)
		}
		return nil

	case AlgRSAPSSSHA512:
		publicKey, ok := entry.Key.(*rsa.PublicKey)
		if !ok {
			return fmt.Errorf("%w: rsa-pss-sha512 requires *rsa.PublicKey, got %T", ErrKeyBinding, entry.Key)
		}
		digest := sha512.Sum512(base)
		opts := &rsa.PSSOptions{SaltLength: rsa.PSSSaltLengthEqualsHash, Hash: crypto.SHA512}
		if err := rsa.VerifyPSS(publicKey, crypto.SHA512, digest[:], signature, opts); err != nil {
			return fmt.Errorf("%w: rsa-pss verification: %v", ErrSignature, err)
		}
		return nil

	default:
		return fmt.Errorf("%w: %q", ErrUnsupportedAlgorithm, alg)
	}
}

// StdlibSign is the default SignFunc used by SignMessage and tests. It
// accepts the matching private/secret key material.
func StdlibSign(alg Algorithm, key any, base []byte) ([]byte, error) {
	switch alg {
	case AlgHMACSHA256:
		secret, ok := key.([]byte)
		if !ok {
			return nil, fmt.Errorf("%w: hmac-sha256 requires []byte secret, got %T", ErrKeyBinding, key)
		}
		mac := hmac.New(sha256.New, secret)
		_, _ = mac.Write(base)
		return mac.Sum(nil), nil

	case AlgEd25519:
		privateKey, ok := key.(ed25519.PrivateKey)
		if !ok || len(privateKey) != ed25519.PrivateKeySize {
			return nil, fmt.Errorf("%w: ed25519 requires ed25519.PrivateKey, got %T", ErrKeyBinding, key)
		}
		return ed25519.Sign(privateKey, base), nil

	case AlgECDSAP256SHA256:
		privateKey, ok := key.(*ecdsa.PrivateKey)
		if !ok || privateKey.Curve == nil || privateKey.Curve.Params().Name != "P-256" {
			return nil, fmt.Errorf("%w: ecdsa-p256-sha256 requires *ecdsa.PrivateKey on P-256, got %T", ErrKeyBinding, key)
		}
		digest := sha256.Sum256(base)
		return ecdsa.SignASN1(rand.Reader, privateKey, digest[:])

	case AlgECDSAP384SHA384:
		privateKey, ok := key.(*ecdsa.PrivateKey)
		if !ok || privateKey.Curve == nil || privateKey.Curve.Params().Name != "P-384" {
			return nil, fmt.Errorf("%w: ecdsa-p384-sha384 requires *ecdsa.PrivateKey on P-384, got %T", ErrKeyBinding, key)
		}
		digest := sha512.Sum384(base)
		return ecdsa.SignASN1(rand.Reader, privateKey, digest[:])

	case AlgRSAV15SHA256:
		privateKey, ok := key.(*rsa.PrivateKey)
		if !ok {
			return nil, fmt.Errorf("%w: rsa-v1_5-sha256 requires *rsa.PrivateKey, got %T", ErrKeyBinding, key)
		}
		digest := sha256.Sum256(base)
		return rsa.SignPKCS1v15(rand.Reader, privateKey, crypto.SHA256, digest[:])

	case AlgRSAPSSSHA512:
		privateKey, ok := key.(*rsa.PrivateKey)
		if !ok {
			return nil, fmt.Errorf("%w: rsa-pss-sha512 requires *rsa.PrivateKey, got %T", ErrKeyBinding, key)
		}
		digest := sha512.Sum512(base)
		opts := &rsa.PSSOptions{SaltLength: rsa.PSSSaltLengthEqualsHash, Hash: crypto.SHA512}
		return rsa.SignPSS(rand.Reader, privateKey, crypto.SHA512, digest[:], opts)

	default:
		return nil, fmt.Errorf("%w: %q", ErrUnsupportedAlgorithm, alg)
	}
}

// StdlibVerify and StdlibSign share the same algorithm/key-type contract.
