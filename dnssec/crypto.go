package dnssec

import (
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rsa"
	"crypto/sha256"
	"crypto/sha512"
	"encoding/binary"
	"fmt"
	"math/big"
	"time"
)

// AlgorithmPolicy is the security policy for DNSSEC signature algorithms.
type AlgorithmPolicy struct {
	// Allowed contains accepted algorithms. If nil, DefaultAllowedAlgorithms is used.
	Allowed map[uint8]bool
}

// DefaultAlgorithmPolicy returns modern algorithms implemented with the Go standard library.
func DefaultAlgorithmPolicy() AlgorithmPolicy {
	return AlgorithmPolicy{Allowed: map[uint8]bool{
		AlgRSASHA256:       true,
		AlgRSASHA512:       true,
		AlgECDSAP256SHA256: true,
		AlgECDSAP384SHA384: true,
		AlgED25519:         true,
	}}
}

// IsWeakSignatureAlgorithm reports deprecated DNSSEC signature/hash algorithms.
// NSEC3's SHA-1 hash parameter is separate and remains supported with iteration limits.
func IsWeakSignatureAlgorithm(algorithm uint8) bool {
	switch algorithm {
	case AlgRSAMD5, AlgDSA, AlgRSASHA1, AlgDSANSEC3SHA1, AlgRSASHA1NSEC3SHA1:
		return true
	default:
		return false
	}
}

// CheckAlgorithm enforces weak-algorithm rejection and the explicit allow-list.
func CheckAlgorithm(algorithm uint8, policy AlgorithmPolicy) error {
	if IsWeakSignatureAlgorithm(algorithm) {
		return fmt.Errorf("%w: algorithm %d is deprecated and disabled", ErrWeakAlgorithm, algorithm)
	}
	if policy.Allowed == nil {
		policy = DefaultAlgorithmPolicy()
	}
	if !policy.Allowed[algorithm] {
		return fmt.Errorf("%w: algorithm %d is not enabled by policy", ErrUnsupportedAlgorithm, algorithm)
	}
	switch algorithm {
	case AlgRSASHA256, AlgRSASHA512, AlgECDSAP256SHA256, AlgECDSAP384SHA384, AlgED25519:
		return nil
	default:
		return fmt.Errorf("%w: algorithm %d has no standard-library verifier", ErrUnsupportedAlgorithm, algorithm)
	}
}

// SignatureVerificationOptions controls one RRSIG verification.
type SignatureVerificationOptions struct {
	Now       time.Time
	StrictTTL bool
	Policy    AlgorithmPolicy
	SkipTime  bool
	QueryName []byte
}

// SignatureResult contains reconstructed canonical data and wildcard status.
type SignatureResult struct {
	SignedOwner []byte
	Wildcard    bool
	Input       []byte
}

// VerifyRRSIG verifies an RRSIG over rrset using key. It enforces strict
// Original TTL equality and RFC 1982 time validity at now.
func VerifyRRSIG(m *Message, rrsigRR *RR, sig *RRSIG, rrset []*RR, key *DNSKEY, now time.Time) (*SignatureResult, error) {
	return VerifyRRSIGOptions(m, rrsigRR, sig, rrset, key, SignatureVerificationOptions{
		Now:       now,
		StrictTTL: true,
		Policy:    DefaultAlgorithmPolicy(),
	})
}

// VerifyRRSIGOptions verifies an RRSIG with caller-controlled policy and TTL mode.
func VerifyRRSIGOptions(m *Message, rrsigRR *RR, sig *RRSIG, rrset []*RR, key *DNSKEY, options SignatureVerificationOptions) (*SignatureResult, error) {
	if sig == nil || key == nil {
		return nil, fmt.Errorf("%w: missing RRSIG or DNSKEY", ErrBadSignature)
	}
	if err := CheckAlgorithm(sig.Algorithm, options.Policy); err != nil {
		return nil, err
	}
	if sig.Algorithm != key.Algorithm {
		return nil, fmt.Errorf("%w: RRSIG algorithm %d != DNSKEY algorithm %d", ErrKeyMismatch, sig.Algorithm, key.Algorithm)
	}
	if sig.KeyTag != key.KeyTag {
		return nil, fmt.Errorf("%w: RRSIG key tag %d != DNSKEY tag %d", ErrKeyMismatch, sig.KeyTag, key.KeyTag)
	}
	if key.Flags&DNSKEYFlagZone == 0 {
		return nil, fmt.Errorf("%w: DNSKEY flags %#x lacks zone key bit", ErrKeyMismatch, key.Flags)
	}
	if !options.SkipTime {
		if options.Now.IsZero() {
			options.Now = time.Now()
		}
		if err := CheckRRSIGTime(sig, options.Now); err != nil {
			return nil, err
		}
	}
	if err := CheckOriginalTTL(sig, rrset, options.StrictTTL); err != nil {
		return nil, err
	}

	input, signedOwner, wildcard, err := BuildSignatureInput(m, rrsigRR, sig, rrset)
	if err != nil {
		return nil, err
	}
	if !NameInZone(signedOwner, sig.SignerWire) {
		return nil, fmt.Errorf("%w: signed owner %s is not within signer zone %s",
			ErrLabels, NameToPresentation(signedOwner), NameToPresentation(sig.SignerWire))
	}
	if err := VerifySignature(sig.Algorithm, key, input, sig.Signature, options.Policy); err != nil {
		return nil, err
	}
	if wildcard && len(options.QueryName) > 0 && !WildcardMatchesQuery(signedOwner, options.QueryName) {
		return nil, fmt.Errorf("%w: reconstructed wildcard %s does not match query %s",
			ErrLabels, NameToPresentation(signedOwner), NameToPresentation(options.QueryName))
	}
	return &SignatureResult{SignedOwner: signedOwner, Wildcard: wildcard, Input: input}, nil
}

// VerifySignature checks a raw DNSSEC signature over the canonical signed bytes.
func VerifySignature(algorithm uint8, key *DNSKEY, signedInput []byte, signature []byte, policy AlgorithmPolicy) error {
	if err := CheckAlgorithm(algorithm, policy); err != nil {
		return err
	}
	if key == nil {
		return fmt.Errorf("%w: nil DNSKEY", ErrBadSignature)
	}
	switch algorithm {
	case AlgRSASHA256, AlgRSASHA512:
		rsaKey, err := ParseRSAPublicKey(key.PublicKey)
		if err != nil {
			return fmt.Errorf("RSA DNSKEY: %w", err)
		}
		var digest []byte
		var hash crypto.Hash
		if algorithm == AlgRSASHA256 {
			sum := sha256.Sum256(signedInput)
			digest = sum[:]
			hash = crypto.SHA256
		} else {
			sum := sha512.Sum512(signedInput)
			digest = sum[:]
			hash = crypto.SHA512
		}
		if err := rsa.VerifyPKCS1v15(rsaKey, hash, digest, signature); err != nil {
			return fmt.Errorf("%w: RSA/%d: %v", ErrBadSignature, algorithm, err)
		}
		return nil
	case AlgECDSAP256SHA256, AlgECDSAP384SHA384:
		curve := elliptic.P256()
		coordinateSize := 32
		var digest []byte
		if algorithm == AlgECDSAP384SHA384 {
			curve = elliptic.P384()
			coordinateSize = 48
			sum := sha512.Sum384(signedInput)
			digest = sum[:]
		} else {
			sum := sha256.Sum256(signedInput)
			digest = sum[:]
		}
		publicKey, err := ParseECDSAPublicKey(key.PublicKey, curve, coordinateSize)
		if err != nil {
			return fmt.Errorf("ECDSA DNSKEY: %w", err)
		}
		if len(signature) != 2*coordinateSize {
			return fmt.Errorf("%w: ECDSA signature length %d, want %d", ErrBadSignature, len(signature), 2*coordinateSize)
		}
		r := new(big.Int).SetBytes(signature[:coordinateSize])
		s := new(big.Int).SetBytes(signature[coordinateSize:])
		if !ecdsa.Verify(publicKey, digest[:], r, s) {
			return fmt.Errorf("%w: ECDSA/%d", ErrBadSignature, algorithm)
		}
		return nil
	case AlgED25519:
		if len(key.PublicKey) != ed25519.PublicKeySize {
			return fmt.Errorf("%w: Ed25519 public key length %d", ErrBadSignature, len(key.PublicKey))
		}
		if len(signature) != ed25519.SignatureSize {
			return fmt.Errorf("%w: Ed25519 signature length %d", ErrBadSignature, len(signature))
		}
		if !ed25519.Verify(ed25519.PublicKey(key.PublicKey), signedInput, signature) {
			return fmt.Errorf("%w: Ed25519", ErrBadSignature)
		}
		return nil
	default:
		return fmt.Errorf("%w: algorithm %d", ErrUnsupportedAlgorithm, algorithm)
	}
}

// ParseRSAPublicKey decodes the RFC 3110 RSA public key wire encoding.
func ParseRSAPublicKey(wireKey []byte) (*rsa.PublicKey, error) {
	if len(wireKey) < 2 {
		return nil, fmt.Errorf("RSA public key too short")
	}
	exponentLength := int(wireKey[0])
	pos := 1
	if exponentLength == 0 {
		if len(wireKey) < 3 {
			return nil, fmt.Errorf("RSA exponent length escape truncated")
		}
		exponentLength = int(binary.BigEndian.Uint16(wireKey[1:3]))
		pos = 3
	}
	if exponentLength == 0 || pos+exponentLength >= len(wireKey) {
		return nil, fmt.Errorf("invalid RSA exponent or modulus boundary")
	}
	exponentBytes := wireKey[pos : pos+exponentLength]
	modulusBytes := wireKey[pos+exponentLength:]
	exponent := int(new(big.Int).SetBytes(exponentBytes).Int64())
	if exponent <= 0 {
		return nil, fmt.Errorf("invalid RSA exponent")
	}
	return &rsa.PublicKey{
		N: new(big.Int).SetBytes(modulusBytes),
		E: exponent,
	}, nil
}

// ParseECDSAPublicKey decodes an uncompressed RFC 6605 ECDSA public key point.
func ParseECDSAPublicKey(wireKey []byte, curve elliptic.Curve, coordinateSize int) (*ecdsa.PublicKey, error) {
	expectedLength := 1 + 2*coordinateSize
	if len(wireKey) != expectedLength || wireKey[0] != 0x04 {
		return nil, fmt.Errorf("expected uncompressed point of %d bytes", expectedLength)
	}
	x := new(big.Int).SetBytes(wireKey[1 : 1+coordinateSize])
	y := new(big.Int).SetBytes(wireKey[1+coordinateSize:])
	publicKey := &ecdsa.PublicKey{Curve: curve, X: x, Y: y}
	if !curve.IsOnCurve(x, y) {
		return nil, fmt.Errorf("ECDSA point is not on curve")
	}
	return publicKey, nil
}
