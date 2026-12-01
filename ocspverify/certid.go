package ocspverify

import (
	"bytes"
	"crypto"
	"crypto/sha1"
	"crypto/x509"
	"fmt"
	"math/big"
)

// CertificatePublicKeyBytes returns the actual subjectPublicKey BIT STRING
// value bytes from an X.509 SubjectPublicKeyInfo. The DER tag, length and
// unused-bits octet are excluded, matching RFC 6960 CertID/ResponderID key
// hash semantics.
func CertificatePublicKeyBytes(certificate *x509.Certificate) ([]byte, error) {
	if certificate == nil {
		return nil, fmt.Errorf("nil certificate")
	}
	spki, err := ParseDER(certificate.RawSubjectPublicKeyInfo)
	if err != nil {
		return nil, fmt.Errorf("parse SubjectPublicKeyInfo: %w", err)
	}
	if spki.Tag.Class != ClassUniversal || spki.Tag.Number != TagSequence {
		return nil, fmt.Errorf("%w: SubjectPublicKeyInfo must be SEQUENCE", ErrMalformedDER)
	}
	reader := newDERReader(spki.Content)
	if _, err := reader.readConstructedUniversal(TagSequence); err != nil {
		return nil, fmt.Errorf("parse SubjectPublicKeyInfo algorithm: %w", err)
	}
	publicKeyNode, err := reader.readUniversal(TagBitString)
	if err != nil {
		return nil, fmt.Errorf("parse subjectPublicKey: %w", err)
	}
	if err := reader.exhaust(); err != nil {
		return nil, fmt.Errorf("parse SubjectPublicKeyInfo: %w", err)
	}
	publicKey, err := parseBitString(publicKeyNode.Content)
	if err != nil {
		return nil, fmt.Errorf("parse subjectPublicKey: %w", err)
	}
	return publicKey.Bytes, nil
}

func certDigest(algorithm OID, allowSHA1 bool) (crypto.Hash, error) {
	switch {
	case algorithm.Equal(OIDSHA256):
		return crypto.SHA256, nil
	case algorithm.Equal(OIDSHA1):
		if !allowSHA1 {
			return 0, ErrSHA1Disabled
		}
		return crypto.SHA1, nil
	default:
		return 0, fmt.Errorf("%w: %s", ErrUnsupportedDigest, algorithm.String())
	}
}

func hashBytes(hash crypto.Hash, inputs ...[]byte) []byte {
	hasher := hash.New()
	for _, input := range inputs {
		_, _ = hasher.Write(input)
	}
	return hasher.Sum(nil)
}

// CalculateCertID computes the RFC 6960 CertID for target using issuer.
// The hash OID must be SHA-256 or SHA-1; SHA-1 is only permitted when
// allowSHA1 is true.
func CalculateCertID(target, issuer *x509.Certificate, hashOID OID, allowSHA1 bool) (*CertID, error) {
	if target == nil || issuer == nil {
		return nil, fmt.Errorf("target and issuer certificates are required")
	}
	digest, err := certDigest(hashOID, allowSHA1)
	if err != nil {
		return nil, err
	}
	keyBytes, err := CertificatePublicKeyBytes(issuer)
	if err != nil {
		return nil, err
	}
	return &CertID{
		Algorithm:      AlgorithmIdentifier{OID: append(OID(nil), hashOID...)},
		IssuerNameHash: hashBytes(digest, issuer.RawSubject),
		IssuerKeyHash:  hashBytes(digest, keyBytes),
		SerialNumber:   new(big.Int).Set(target.SerialNumber),
	}, nil
}

func certIDMatches(certID CertID, target, issuer *x509.Certificate, allowSHA1 bool) (bool, error) {
	if target == nil || issuer == nil || certID.SerialNumber == nil {
		return false, fmt.Errorf("CertID matching requires target, issuer and serial")
	}
	digest, err := certDigest(certID.Algorithm.OID, allowSHA1)
	if err != nil {
		return false, err
	}
	keyBytes, err := CertificatePublicKeyBytes(issuer)
	if err != nil {
		return false, err
	}
	expectedNameHash := hashBytes(digest, issuer.RawSubject)
	expectedKeyHash := hashBytes(digest, keyBytes)

	if !bytes.Equal(certID.IssuerNameHash, expectedNameHash) {
		return false, nil
	}
	if !bytes.Equal(certID.IssuerKeyHash, expectedKeyHash) {
		return false, nil
	}
	return certID.SerialNumber.Cmp(target.SerialNumber) == 0, nil
}

func responderKeyHash(certificate *x509.Certificate) ([]byte, error) {
	keyBytes, err := CertificatePublicKeyBytes(certificate)
	if err != nil {
		return nil, err
	}
	sum := sha1.Sum(keyBytes)
	return sum[:], nil
}
