package rfc3161

import (
	"bytes"
	"crypto"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/x509"
	"encoding/asn1"
	"fmt"
	"math/big"
)

var oidExtKeyUsage = asn1.ObjectIdentifier{2, 5, 29, 37}

// digestForOID maps a digest AlgorithmIdentifier onto a crypto.Hash,
// rejecting MD5/SHA-1 downgrades and non-canonical parameters.
func digestForOID(alg algorithmIdentifier) (crypto.Hash, error) {
	var h crypto.Hash
	switch {
	case alg.Algorithm.Equal(oidDigestSHA256):
		h = crypto.SHA256
	case alg.Algorithm.Equal(oidDigestSHA384):
		h = crypto.SHA384
	case alg.Algorithm.Equal(oidDigestSHA512):
		h = crypto.SHA512
	case alg.Algorithm.Equal(oidDigestSHA1), alg.Algorithm.Equal(oidDigestMD5):
		return 0, fmt.Errorf("%w: legacy digest %v is forbidden", ErrDigestAlgorithm, alg.Algorithm)
	default:
		return 0, fmt.Errorf("%w: unknown digest OID %v", ErrDigestAlgorithm, alg.Algorithm)
	}
	if !paramsAbsentOrNull(alg.Parameters) {
		return 0, fmt.Errorf("%w: digest algorithm parameters must be absent or NULL", ErrDigestAlgorithm)
	}
	if !h.Available() {
		return 0, fmt.Errorf("%w: hash %v unavailable in this binary", ErrDigestAlgorithm, h)
	}
	return h, nil
}

func signatureHashForOID(alg algorithmIdentifier) (crypto.Hash, error) {
	var h crypto.Hash
	switch {
	case alg.Algorithm.Equal(oidSigRSA256), alg.Algorithm.Equal(oidSigECDSA256):
		h = crypto.SHA256
	case alg.Algorithm.Equal(oidSigRSA384), alg.Algorithm.Equal(oidSigECDSA384):
		h = crypto.SHA384
	case alg.Algorithm.Equal(oidSigRSA512), alg.Algorithm.Equal(oidSigECDSA512):
		h = crypto.SHA512
	default:
		return 0, fmt.Errorf("%w: unsupported signature OID %v", ErrSignatureAlgorithm, alg.Algorithm)
	}
	if !paramsAbsentOrNull(alg.Parameters) {
		return 0, fmt.Errorf("%w: signature algorithm parameters must be absent or NULL", ErrSignatureAlgorithm)
	}
	return h, nil
}

// paramsAbsentOrNull allows RFC 4055 absent parameters as well as the
// canonical NULL parameters used by sha256WithRSAEncryption.
func paramsAbsentOrNull(p asn1.RawValue) bool {
	if len(p.FullBytes) == 0 {
		return true
	}
	return p.Tag == asn1.TagNull && p.Class == asn1.ClassUniversal && len(p.Bytes) == 0
}

// buildCertSets parses the embedded certificate bag. The leaf is the
// DigitalSignature-bearing certificate; all others feed the intermediate pool.
func buildCertSets(rawCerts [][]byte) (*x509.Certificate, *x509.CertPool, error) {
	if len(rawCerts) == 0 {
		return nil, nil, fmt.Errorf("%w: SignedData carries no certificates", ErrInvalidTSACertificate)
	}
	pool := x509.NewCertPool()
	var leaf *x509.Certificate
	for _, raw := range rawCerts {
		cert, err := x509.ParseCertificate(raw)
		if err != nil {
			return nil, nil, fmt.Errorf("%w: cannot parse embedded certificate: %v", ErrInvalidTSACertificate, err)
		}
		if cert.KeyUsage != 0 && cert.KeyUsage&x509.KeyUsageDigitalSignature == 0 {
			pool.AddCert(cert)
			continue
		}
		if leaf != nil {
			return nil, nil, fmt.Errorf("%w: multiple potential signing leaf certificates present", ErrInvalidTSACertificate)
		}
		leaf = cert
	}
	if leaf == nil {
		return nil, nil, fmt.Errorf("%w: no digital-signature leaf certificate found", ErrInvalidTSACertificate)
	}
	return leaf, pool, nil
}

// matchSignerID accepts both issuerAndSerialNumber and subjectKeyIdentifier
// (RFC 5652 5.3) and requires an exact match against the leaf.
func matchSignerID(leaf *x509.Certificate, sid asn1.RawValue) error {
	var ias struct {
		Issuer       asn1.RawValue
		SerialNumber *big.Int
	}
	if _, err := asn1.Unmarshal(sid.FullBytes, &ias); err == nil && ias.SerialNumber != nil {
		if bytes.Equal(ias.Issuer.FullBytes, leaf.RawIssuer) && ias.SerialNumber.Cmp(leaf.SerialNumber) == 0 {
			return nil
		}
		return ErrSignerNotFound
	}
	// [0] IMPLICIT SubjectKeyIdentifier ::= OCTET STRING
	if sid.Class == asn1.ClassContextSpecific && sid.Tag == 0 && !sid.IsCompound {
		if len(leaf.SubjectKeyId) > 0 && bytes.Equal(sid.Bytes, leaf.SubjectKeyId) {
			return nil
		}
	}
	return ErrSignerNotFound
}

// enforceTSAEKUGate implements the RFC 3161 2.3 hard gate: the ExtKeyUsage
// extension MUST be critical, present, and contain exactly id-kp-timeStamping.
func enforceTSAEKUGate(leaf *x509.Certificate) error {
	for _, ext := range leaf.Extensions {
		if !ext.Id.Equal(oidExtKeyUsage) {
			continue
		}
		if !ext.Critical {
			return fmt.Errorf("%w: ExtKeyUsage extension is not critical", ErrInvalidTSACertificate)
		}
		var oids []asn1.ObjectIdentifier
		if err := unmarshalStrict(ext.Value, &oids); err != nil {
			return fmt.Errorf("%w: malformed ExtKeyUsage: %v", ErrInvalidTSACertificate, err)
		}
		if len(oids) != 1 || !oids[0].Equal(oidEKUTimeStamping) {
			return fmt.Errorf("%w: critical ExtKeyUsage must contain exactly id-kp-timeStamping, got %v",
				ErrInvalidTSACertificate, oids)
		}
		return nil
	}
	return fmt.Errorf("%w: certificate has no ExtKeyUsage extension", ErrInvalidTSACertificate)
}

// parseSignedAttrs decodes the IMPLICIT [0] SET OF Attribute and rejects
// duplicate attribute types.
func parseSignedAttrs(implicitFull []byte) (map[string]attribute, error) {
	setDER := make([]byte, len(implicitFull))
	copy(setDER, implicitFull)
	setDER[0] = 0x31 // [0] IMPLICIT SET -> universal SET
	// encoding/asn1 only accepts SEQUENCE at a slice/struct top level.
	// Flipping the tag cannot change element boundaries; the original SET
	// bytes remain the signed input (RFC 5652 5.4).
	parseDER := make([]byte, len(setDER))
	copy(parseDER, setDER)
	parseDER[0] = 0x30
	var items []attribute
	if rest, err := asn1.Unmarshal(parseDER, &items); err != nil || len(rest) != 0 {
		return nil, fmt.Errorf("%w: %v", ErrSignedAttrs, err)
	}
	attrs := make(map[string]attribute)
	for _, attr := range items {
		key := attr.Type.String()
		if _, exists := attrs[key]; exists {
			return nil, fmt.Errorf("%w: duplicate signed attribute %s", ErrSignedAttrs, key)
		}
		attrs[key] = attr
	}
	return attrs, nil
}

// setBodyAsSequence rewrites a full SET TLV into a SEQUENCE TLV with the
// same body so encoding/asn1 slice unmarshalling will accept it.
func setBodyAsSequence(setFull []byte) []byte {
	out := make([]byte, len(setFull))
	copy(out, setFull)
	out[0] = 0x30
	return out
}

func checkContentTypeAttr(attrs map[string]attribute, want asn1.ObjectIdentifier) error {
	attr, ok := attrs[oidAttrContentType.String()]
	if !ok {
		return fmt.Errorf("%w: mandatory contentType attribute absent", ErrSignedAttrs)
	}
	var got asn1.ObjectIdentifier
	if rest, err := asn1.Unmarshal(attr.Values.Bytes, &got); err != nil || len(rest) != 0 {
		return fmt.Errorf("%w: malformed contentType attribute", ErrSignedAttrs)
	}
	if !got.Equal(want) {
		return fmt.Errorf("%w: signedAttrs contentType %v does not bind id-ct-TSTInfo", ErrSignedAttrs, got)
	}
	return nil
}

func checkMessageDigestAttr(attrs map[string]attribute, tstDER []byte, h crypto.Hash) error {
	attr, ok := attrs[oidAttrMessageDigest.String()]
	if !ok {
		return fmt.Errorf("%w: mandatory messageDigest attribute absent", ErrSignedAttrs)
	}
	var got []byte
	if rest, err := asn1.Unmarshal(attr.Values.Bytes, &got); err != nil || len(rest) != 0 {
		return fmt.Errorf("%w: malformed messageDigest attribute", ErrSignedAttrs)
	}
	hasher := h.New()
	hasher.Write(tstDER)
	want := hasher.Sum(nil)
	if !bytes.Equal(got, want) {
		return fmt.Errorf("%w: attribute digest %x != digest of TSTInfo %x", ErrMessageDigest, got, want)
	}
	return nil
}

// checkESSBinding enforces signingCertificate(V2) when present. Both are
// recommended by RFC 3161; a present-but-wrong binding is an attack.
func checkESSBinding(attrs map[string]attribute, leaf *x509.Certificate) error {
	if attr, ok := attrs[oidAttrSigningCertificate2.String()]; ok {
		// attrValues SET contains one SigningCertificateV2 SEQUENCE whose
		// first field is SEQUENCE OF ESSCertIDv2. Flip the SET tag to
		// SEQUENCE so a struct codec accepts the identical body.
		body := setBodyAsSequence(attr.Values.FullBytes)
		var scv2 struct {
			Certs []essCertIDv2
		}
		if rest, err := asn1.Unmarshal(body, &scv2); err != nil || len(rest) != 0 || len(scv2.Certs) == 0 {
			return fmt.Errorf("%w: malformed signingCertificateV2", ErrESSCertID)
		}
		ids := scv2.Certs
		h := crypto.SHA256
		if len(ids[0].HashAlgorithm.Algorithm) != 0 {
			var err error
			h, err = digestForOID(ids[0].HashAlgorithm)
			if err != nil {
				return fmt.Errorf("%w: signingCertificateV2 uses weak digest", ErrESSCertID)
			}
		}
		hasher := h.New()
		hasher.Write(leaf.Raw)
		if !bytes.Equal(ids[0].CertHash, hasher.Sum(nil)) {
			return fmt.Errorf("%w: certHash does not match the DER of the TSA leaf", ErrESSCertID)
		}
		return nil
	}
	if attr, ok := attrs[oidAttrSigningCertificate.String()]; ok {
		body := setBodyAsSequence(attr.Values.FullBytes)
		var sc struct {
			Certs []essCertID
		}
		if rest, err := asn1.Unmarshal(body, &sc); err != nil || len(rest) != 0 || len(sc.Certs) == 0 {
			return fmt.Errorf("%w: malformed signingCertificate", ErrESSCertID)
		}
		ids := sc.Certs
		sum := sha1.Sum(leaf.Raw)
		if !bytes.Equal(ids[0].CertHash, sum[:]) {
			return fmt.Errorf("%w: SHA-1 certHash does not match the TSA leaf", ErrESSCertID)
		}
		return nil
	}
	return nil
}

// canonicalSignedAttrsDER returns DER(SET OF signedAttrs): the IMPLICIT [0]
// wrapper tag is replaced by the universal SET tag while the content is left
// untouched (RFC 5652 5.4).
func canonicalSignedAttrsDER(implicitFull []byte) []byte {
	out := make([]byte, len(implicitFull))
	copy(out, implicitFull)
	out[0] = 0x31
	return out
}

func verifyTSASignature(leaf *x509.Certificate, h crypto.Hash, signed, signature []byte) error {
	switch pub := leaf.PublicKey.(type) {
	case *rsa.PublicKey:
		hasher := h.New()
		hasher.Write(signed)
		if err := rsa.VerifyPKCS1v15(pub, h, hasher.Sum(nil), signature); err != nil {
			return fmt.Errorf("%w: %v", ErrSignature, err)
		}
	default:
		// ECDSA and other algorithms share the certificate generic verifier.
		if err := leaf.CheckSignature(leaf.SignatureAlgorithm, signed, signature); err != nil {
			return fmt.Errorf("%w: %v", ErrSignature, err)
		}
	}
	return nil
}
