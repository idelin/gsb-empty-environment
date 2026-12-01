package ocspverify_test

import (
	"bytes"
	"crypto"
	"crypto/ecdsa"
	"crypto/ed25519"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/rsa"
	"crypto/sha1"
	"crypto/sha256"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"math/big"
	"testing"
	"time"

	"formal.local/w02-f8efd6b2df/ocspverify"
)

var testNow = time.Date(2026, time.December, 2, 2, 30, 0, 0, time.UTC)

func mustECKey(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ECDSA key: %v", err)
	}
	return key
}

func mustRSAKey(t *testing.T, bits int) *rsa.PrivateKey {
	t.Helper()
	key, err := rsa.GenerateKey(rand.Reader, bits)
	if err != nil {
		t.Fatalf("generate RSA key: %v", err)
	}
	return key
}

func mustCreateCertificate(t *testing.T, template, parent *x509.Certificate, publicKey any, signer crypto.Signer) *x509.Certificate {
	t.Helper()
	der, err := x509.CreateCertificate(rand.Reader, template, parent, publicKey, signer)
	if err != nil {
		t.Fatalf("create certificate: %v", err)
	}
	certificate, err := x509.ParseCertificate(der)
	if err != nil {
		t.Fatalf("parse created certificate: %v", err)
	}
	return certificate
}

func ptrTime(value time.Time) *time.Time {
	return &value
}

func testPolicy(now time.Time) ocspverify.Policy {
	return ocspverify.Policy{
		Now:          now,
		ClockSkew:    time.Minute,
		MaxFreshness: 7 * 24 * time.Hour,
	}
}

type ecFixture struct {
	now           time.Time
	caKey         *ecdsa.PrivateKey
	caCert        *x509.Certificate
	targetKey     *ecdsa.PrivateKey
	targetCert    *x509.Certificate
	otherKey      *ecdsa.PrivateKey
	otherCert     *x509.Certificate
	responderKey  *ecdsa.PrivateKey
	responderCert *x509.Certificate
	rogueKey      *ecdsa.PrivateKey
	rogueCert     *x509.Certificate
}

func newECFixture(t *testing.T) *ecFixture {
	t.Helper()
	now := testNow
	caKey := mustECKey(t)
	caTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{Country: []string{"CN"}, Organization: []string{"Test OCSP CA"}, CommonName: "Test OCSP Root CA"},
		NotBefore:             now.Add(-24 * time.Hour),
		NotAfter:              now.Add(10 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		SignatureAlgorithm:    x509.ECDSAWithSHA256,
	}
	caCert := mustCreateCertificate(t, caTemplate, caTemplate, caKey.Public(), caKey)

	targetKey := mustECKey(t)
	targetTemplate := &x509.Certificate{
		SerialNumber:       big.NewInt(1001),
		Subject:            pkix.Name{Organization: []string{"Test"}, CommonName: "target.example"},
		DNSNames:           []string{"target.example"},
		NotBefore:          now.Add(-time.Hour),
		NotAfter:           now.Add(365 * 24 * time.Hour),
		KeyUsage:           x509.KeyUsageDigitalSignature,
		ExtKeyUsage:        []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		SignatureAlgorithm: x509.ECDSAWithSHA256,
	}
	targetCert := mustCreateCertificate(t, targetTemplate, caCert, targetKey.Public(), caKey)

	otherKey := mustECKey(t)
	otherTemplate := &x509.Certificate{
		SerialNumber:       big.NewInt(1002),
		Subject:            pkix.Name{Organization: []string{"Test"}, CommonName: "other.example"},
		DNSNames:           []string{"other.example"},
		NotBefore:          now.Add(-time.Hour),
		NotAfter:           now.Add(365 * 24 * time.Hour),
		KeyUsage:           x509.KeyUsageDigitalSignature,
		ExtKeyUsage:        []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		SignatureAlgorithm: x509.ECDSAWithSHA256,
	}
	otherCert := mustCreateCertificate(t, otherTemplate, caCert, otherKey.Public(), caKey)

	responderKey := mustECKey(t)
	responderTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(2001),
		Subject:               pkix.Name{Organization: []string{"Test"}, CommonName: "OCSP Responder"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature,
		BasicConstraintsValid: true,
		IsCA:                  false,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageOCSPSigning},
		SignatureAlgorithm:    x509.ECDSAWithSHA256,
	}
	responderCert := mustCreateCertificate(t, responderTemplate, caCert, responderKey.Public(), caKey)

	rogueKey := mustECKey(t)
	rogueTemplate := &x509.Certificate{
		SerialNumber:          big.NewInt(2002),
		Subject:               pkix.Name{Organization: []string{"Test"}, CommonName: "Rogue OCSP Responder"},
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(24 * time.Hour),
		KeyUsage:              x509.KeyUsageDigitalSignature,
		BasicConstraintsValid: true,
		IsCA:                  false,
		ExtKeyUsage:           []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		SignatureAlgorithm:    x509.ECDSAWithSHA256,
	}
	rogueCert := mustCreateCertificate(t, rogueTemplate, caCert, rogueKey.Public(), caKey)

	return &ecFixture{
		now:           now,
		caKey:         caKey,
		caCert:        caCert,
		targetKey:     targetKey,
		targetCert:    targetCert,
		otherKey:      otherKey,
		otherCert:     otherCert,
		responderKey:  responderKey,
		responderCert: responderCert,
		rogueKey:      rogueKey,
		rogueCert:     rogueCert,
	}
}

type ocspBuildConfig struct {
	Target            *x509.Certificate
	Issuer            *x509.Certificate
	CertIDSerial      *big.Int
	HashOID           []int
	Signer            crypto.Signer
	SignerCert        *x509.Certificate
	SignOID           []int
	IncludeSignerCert bool
	ResponderMode     string
	Status            string
	RevokedAt         time.Time
	ThisUpdate        time.Time
	NextUpdate        *time.Time
	OmitNextUpdate    bool
	ProducedAt        time.Time
	Nonce             []byte
}

func buildOCSPResponse(t *testing.T, cfg ocspBuildConfig) []byte {
	t.Helper()
	if cfg.Target == nil || cfg.Issuer == nil || cfg.Signer == nil {
		t.Fatal("Target, Issuer and Signer are required")
	}

	producedAt := cfg.ProducedAt
	if producedAt.IsZero() {
		producedAt = testNow
	}
	thisUpdate := cfg.ThisUpdate
	if thisUpdate.IsZero() {
		thisUpdate = testNow.Add(-time.Minute)
	}

	hashOID := ocspverify.OID(cfg.HashOID)
	if len(hashOID) == 0 {
		hashOID = ocspverify.OIDSHA256
	}
	certID, err := ocspverify.CalculateCertID(cfg.Target, cfg.Issuer, hashOID, true)
	if err != nil {
		t.Fatalf("calculate CertID: %v", err)
	}
	if cfg.CertIDSerial != nil {
		certID.SerialNumber = new(big.Int).Set(cfg.CertIDSerial)
	}
	certIDDER := derSequence(
		derSequence(derOID(certID.Algorithm.OID), derNull()),
		derOctetString(certID.IssuerNameHash),
		derOctetString(certID.IssuerKeyHash),
		derInteger(certID.SerialNumber),
	)

	var statusDER []byte
	switch cfg.Status {
	case "", "good":
		statusDER = []byte{0x80, 0x00}
	case "unknown":
		statusDER = []byte{0x82, 0x00}
	case "revoked":
		revokedAt := cfg.RevokedAt
		if revokedAt.IsZero() {
			revokedAt = thisUpdate
		}
		statusDER = derTLV(0xa1, derSequence(derGeneralizedTime(revokedAt)))
	default:
		t.Fatalf("unknown status %q", cfg.Status)
	}

	singleResponseParts := [][]byte{
		certIDDER,
		statusDER,
		derGeneralizedTime(thisUpdate),
	}
	if !cfg.OmitNextUpdate {
		nextUpdate := cfg.NextUpdate
		if nextUpdate == nil {
			nextUpdate = ptrTime(testNow.Add(24 * time.Hour))
		}
		singleResponseParts = append(singleResponseParts, derTLV(0xa0, derGeneralizedTime(*nextUpdate)))
	}
	singleResponseDER := derSequence(singleResponseParts...)

	var responderIDDER []byte
	switch cfg.ResponderMode {
	case "", "name-signer":
		if cfg.SignerCert == nil {
			t.Fatal("SignerCert required for name-signer ResponderID")
		}
		responderIDDER = derTLV(0xa1, cfg.SignerCert.RawSubject)
	case "name-issuer":
		responderIDDER = derTLV(0xa1, cfg.Issuer.RawSubject)
	case "key-signer":
		if cfg.SignerCert == nil {
			t.Fatal("SignerCert required for key-signer ResponderID")
		}
		keyBytes, err := ocspverify.CertificatePublicKeyBytes(cfg.SignerCert)
		if err != nil {
			t.Fatalf("extract signer key: %v", err)
		}
		keyHash := sha1.Sum(keyBytes)
		responderIDDER = derTLV(0xa2, derOctetString(keyHash[:]))
	case "key-issuer":
		keyBytes, err := ocspverify.CertificatePublicKeyBytes(cfg.Issuer)
		if err != nil {
			t.Fatalf("extract issuer key: %v", err)
		}
		keyHash := sha1.Sum(keyBytes)
		responderIDDER = derTLV(0xa2, derOctetString(keyHash[:]))
	default:
		t.Fatalf("unsupported ResponderMode %q", cfg.ResponderMode)
	}

	var responseExtensions [][]byte
	if len(cfg.Nonce) > 0 {
		responseExtensions = append(responseExtensions, encodeNonceExtension(cfg.Nonce))
	}

	tbsParts := [][]byte{
		derTLV(0xa0, derInteger(big.NewInt(0))),
		responderIDDER,
		derGeneralizedTime(producedAt),
		derSequence(singleResponseDER),
	}
	if len(responseExtensions) > 0 {
		tbsParts = append(tbsParts, derTLV(0xa1, derSequence(responseExtensions...)))
	}
	tbsResponseData := derSequence(tbsParts...)

	signOID := ocspverify.OID(cfg.SignOID)
	if len(signOID) == 0 {
		signOID = ocspverify.OIDECDSAWithSHA256
	}
	signatureAlgorithmDER := signatureAlgorithmDER(t, signOID)
	signature := signDERTBS(t, cfg.Signer, signOID, tbsResponseData)

	basicParts := [][]byte{
		tbsResponseData,
		signatureAlgorithmDER,
		derBitString(signature),
	}
	if cfg.IncludeSignerCert {
		if cfg.SignerCert == nil {
			t.Fatal("SignerCert required when IncludeSignerCert is set")
		}
		certificateSequence := derSequence(cfg.SignerCert.Raw)
		basicParts = append(basicParts, derTLV(0xa0, certificateSequence))
	}
	basicResponse := derSequence(basicParts...)
	responseBytes := derSequence(
		derOID(ocspverify.OIDOCSPBasic),
		derOctetString(basicResponse),
	)
	return derSequence(derEnumerated(0), derTLV(0xa0, responseBytes))
}

func signatureAlgorithmDER(t *testing.T, oid ocspverify.OID) []byte {
	t.Helper()
	switch {
	case oid.Equal(ocspverify.OIDSHA1WithRSA),
		oid.Equal(ocspverify.OIDSHA256WithRSA),
		oid.Equal(ocspverify.OIDSHA384WithRSA),
		oid.Equal(ocspverify.OIDSHA512WithRSA):
		return derSequence(derOID(oid), derNull())
	default:
		return derSequence(derOID(oid))
	}
}

func signDERTBS(t *testing.T, signer crypto.Signer, oid ocspverify.OID, tbs []byte) []byte {
	t.Helper()
	switch {
	case oid.Equal(ocspverify.OIDSHA256WithRSA):
		privateKey, ok := signer.(*rsa.PrivateKey)
		if !ok {
			t.Fatalf("RSA OID with %T signer", signer)
		}
		digest := sha256.Sum256(tbs)
		signature, err := rsa.SignPKCS1v15(rand.Reader, privateKey, crypto.SHA256, digest[:])
		if err != nil {
			t.Fatalf("RSA sign: %v", err)
		}
		return signature

	case oid.Equal(ocspverify.OIDSHA1WithRSA):
		privateKey, ok := signer.(*rsa.PrivateKey)
		if !ok {
			t.Fatalf("RSA OID with %T signer", signer)
		}
		digest := sha1.Sum(tbs)
		signature, err := rsa.SignPKCS1v15(rand.Reader, privateKey, crypto.SHA1, digest[:])
		if err != nil {
			t.Fatalf("RSA SHA-1 sign: %v", err)
		}
		return signature

	case oid.Equal(ocspverify.OIDECDSAWithSHA1):
		privateKey, ok := signer.(*ecdsa.PrivateKey)
		if !ok {
			t.Fatalf("ECDSA OID with %T signer", signer)
		}
		digest := sha1.Sum(tbs)
		signature, err := ecdsa.SignASN1(rand.Reader, privateKey, digest[:])
		if err != nil {
			t.Fatalf("ECDSA SHA-1 sign: %v", err)
		}
		return signature

	case oid.Equal(ocspverify.OIDECDSAWithSHA256):
		privateKey, ok := signer.(*ecdsa.PrivateKey)
		if !ok {
			t.Fatalf("ECDSA OID with %T signer", signer)
		}
		digest := sha256.Sum256(tbs)
		signature, err := ecdsa.SignASN1(rand.Reader, privateKey, digest[:])
		if err != nil {
			t.Fatalf("ECDSA SHA-256 sign: %v", err)
		}
		return signature

	case oid.Equal(ocspverify.OIDEd25519):
		privateKey, ok := signer.(ed25519.PrivateKey)
		if !ok {
			t.Fatalf("Ed25519 OID with %T signer", signer)
		}
		return ed25519.Sign(privateKey, tbs)

	default:
		t.Fatalf("unsupported test signature OID %s", oid.String())
		return nil
	}
}

func encodeNonceExtension(nonce []byte) []byte {
	return derSequence(
		derOID(ocspverify.OIDOCSPNonce),
		derOctetString(derOctetString(nonce)),
	)
}

func derTLV(tag byte, content []byte) []byte {
	result := []byte{tag}
	result = appendDERLength(result, len(content))
	return append(result, content...)
}

func appendDERLength(buffer []byte, length int) []byte {
	if length < 128 {
		return append(buffer, byte(length))
	}
	var lengthBytes []byte
	for value := length; value > 0; value >>= 8 {
		lengthBytes = append([]byte{byte(value & 0xff)}, lengthBytes...)
	}
	buffer = append(buffer, 0x80|byte(len(lengthBytes)))
	return append(buffer, lengthBytes...)
}

func derSequence(items ...[]byte) []byte {
	return derTLV(0x30, bytes.Join(items, nil))
}

func derEnumerated(value int) []byte {
	return derTLV(0x0a, []byte{byte(value)})
}

func derInteger(value *big.Int) []byte {
	content := value.Bytes()
	if len(content) == 0 {
		content = []byte{0}
	}
	if content[0]&0x80 != 0 {
		content = append([]byte{0}, content...)
	}
	return derTLV(0x02, content)
}

func derOctetString(content []byte) []byte {
	return derTLV(0x04, content)
}

func derBitString(content []byte) []byte {
	return derTLV(0x03, append([]byte{0}, content...))
}

func derNull() []byte {
	return []byte{0x05, 0x00}
}

func derGeneralizedTime(value time.Time) []byte {
	return derTLV(0x18, []byte(value.UTC().Format("20060102150405")+"Z"))
}

func derOID(oid []int) []byte {
	if len(oid) < 2 {
		panic("OID requires at least two arcs")
	}
	content := appendBase128(nil, uint64(oid[0]*40+oid[1]))
	for _, arc := range oid[2:] {
		content = appendBase128(content, uint64(arc))
	}
	return derTLV(0x06, content)
}

func appendBase128(buffer []byte, value uint64) []byte {
	groups := []byte{byte(value & 0x7f)}
	for value >>= 7; value > 0; value >>= 7 {
		groups = append([]byte{byte(value&0x7f) | 0x80}, groups...)
	}
	return append(buffer, groups...)
}

func issuerKeyHashWithStdASN1(t *testing.T, issuer *x509.Certificate, hash func([]byte) []byte) []byte {
	t.Helper()
	var spki struct {
		Algorithm pkix.AlgorithmIdentifier
		PublicKey asn1.BitString
	}
	if _, err := asn1.Unmarshal(issuer.RawSubjectPublicKeyInfo, &spki); err != nil {
		t.Fatalf("std asn1 unmarshal SPKI: %v", err)
	}
	return hash(spki.PublicKey.Bytes)
}
