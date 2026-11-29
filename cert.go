package rpki

import (
	"crypto/rsa"
	"crypto/x509"
	"errors"
	"time"
)

// rsaPublicKeyMinBits mirrors the RPKI requirement that RSA keys used for
// signature verification be at least 2048 bits (RFC 7935).
const rsaPublicKeyMinBits = 2048

// extractKeyIdentifier parses a SubjectKeyIdentifier OCTET STRING extension
// value (2.5.29.14) using the strict DER decoder.
func extractSubjectKeyIdentifier(extValue []byte) ([]byte, error) {
	node, err := parseTLV(extValue)
	if err != nil {
		return nil, err
	}
	if err := expectUniversal(node, tagOctetString, false); err != nil {
		return nil, err
	}
	if len(node.value) == 0 {
		return nil, errors.New("rpki: empty subject key identifier")
	}
	return node.value, nil
}

// extractAuthorityKeyIdentifier parses an AuthorityKeyIdentifier extension
// (2.5.29.35) and returns the keyIdentifier OCTET STRING. Only the
// keyIdentifier [0] field is meaningful for RPKI state isolation.
func extractAuthorityKeyIdentifier(extValue []byte) ([]byte, error) {
	outer, err := parseTLV(extValue)
	if err != nil {
		return nil, err
	}
	if err := expectUniversal(outer, tagSequence, true); err != nil {
		return nil, err
	}
	children, err := parseChildren(outer.value)
	if err != nil {
		return nil, err
	}
	for _, child := range children {
		if child.isContext(0, false) {
			if len(child.value) == 0 {
				return nil, errors.New("rpki: empty authority key identifier")
			}
			return child.value, nil
		}
	}
	return nil, errors.New("rpki: authority key identifier without keyIdentifier field")
}

// validateEECertificate enforces the RFC 6487 profile checks that can be
// decided from the certificate alone: EE role, digitalSignature usage,
// RSA key strength and validity at now (with optional clock skew).
func validateEECertificate(cert *x509.Certificate, now time.Time, skew time.Duration) error {
	if cert.IsCA {
		return errors.New("rpki: embedded certificate must be an end-entity certificate")
	}
	if cert.KeyUsage != 0 && cert.KeyUsage&x509.KeyUsageDigitalSignature == 0 {
		return errors.New("rpki: EE certificate is not valid for digitalSignature")
	}
	pub, ok := cert.PublicKey.(*rsa.PublicKey)
	if !ok {
		return errors.New("rpki: only RSA EE keys are supported")
	}
	if pub.N.BitLen() < rsaPublicKeyMinBits {
		return errors.New("rpki: RSA key shorter than 2048 bits")
	}
	if now.Add(skew).Before(cert.NotBefore) || now.Add(-skew).After(cert.NotAfter) {
		return ErrCertificateExpired
	}
	return nil
}

// verifyAgainstCA checks that the EE certificate was issued by parent and
// carries the parent's subject key identifier in its AKI extension.
func verifyAgainstCA(ee, parent *x509.Certificate) error {
	if err := ee.CheckSignatureFrom(parent); err != nil {
		return err
	}
	if len(ee.AuthorityKeyId) == 0 || len(parent.SubjectKeyId) == 0 {
		return errors.New("rpki: missing key identifiers for chain verification")
	}
	if !equalBytes(ee.AuthorityKeyId, parent.SubjectKeyId) {
		return errors.New("rpki: EE AKI does not match CA subject key identifier")
	}
	return nil
}

func equalBytes(a, b []byte) bool {
	if len(a) != len(b) {
		return false
	}
	for i := range a {
		if a[i] != b[i] {
			return false
		}
	}
	return true
}
