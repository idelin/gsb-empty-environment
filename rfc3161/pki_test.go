package rfc3161

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"math/big"
	"strconv"
	"strings"
	"time"
)

const testPolicy = "1.2.3.4.5.6.7.8.9.1"

type testPKI struct {
	rootCert *x509.Certificate
	rootKey  *ecdsa.PrivateKey
	intCert  *x509.Certificate
	intKey   *ecdsa.PrivateKey
	leafCert *x509.Certificate
	leafKey  *ecdsa.PrivateKey
	roots    *x509.CertPool
}

func newTestPKI() *testPKI {
	pki := &testPKI{}
	pki.rootKey, _ = ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	pki.intKey, _ = ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	pki.leafKey, _ = ecdsa.GenerateKey(elliptic.P256(), rand.Reader)

	rootTmpl := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "Test Root CA"},
		NotBefore:             time.Now().Add(-24 * time.Hour),
		NotAfter:              time.Now().Add(10 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	rootDER, err := x509.CreateCertificate(rand.Reader, rootTmpl, rootTmpl, &pki.rootKey.PublicKey, pki.rootKey)
	mustOK(err)
	pki.rootCert, err = x509.ParseCertificate(rootDER)
	mustOK(err)

	intTmpl := &x509.Certificate{
		SerialNumber:          big.NewInt(2),
		Subject:               pkix.Name{CommonName: "Test Intermediate CA"},
		NotBefore:             time.Now().Add(-24 * time.Hour),
		NotAfter:              time.Now().Add(5 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	intDER, err := x509.CreateCertificate(rand.Reader, intTmpl, pki.rootCert, &pki.intKey.PublicKey, pki.rootKey)
	mustOK(err)
	pki.intCert, err = x509.ParseCertificate(intDER)
	mustOK(err)

	leafTmpl := tsaLeafTemplate(big.NewInt(3), time.Now().Add(-time.Hour), time.Now().Add(365*24*time.Hour), nil, true)
	pki.leafCert = pki.mustIssueLeaf(leafTmpl)

	pki.roots = x509.NewCertPool()
	pki.roots.AddCert(pki.rootCert)
	return pki
}

// tsaLeafTemplate builds a leaf template with configurable EKU handling so
// tests can exercise the RFC 3161 2.3 hard gate from both sides.
func tsaLeafTemplate(serial *big.Int, notBefore, notAfter time.Time, extraEKUs []x509.ExtKeyUsage, criticalEKU bool) *x509.Certificate {
	// ExtKeyUsage is left empty: x509.CreateCertificate rejects an
	// ExtraExtension whose OID duplicates a built-in extension. The EKU
	// extension (with controlled criticality) is emitted manually below.
	tmpl := &x509.Certificate{
		SerialNumber:          serial,
		Subject:               pkix.Name{CommonName: "Test TSA"},
		NotBefore:             notBefore,
		NotAfter:              notAfter,
		BasicConstraintsValid: true,
		IsCA:                  false,
		KeyUsage:              x509.KeyUsageDigitalSignature,
	}
	// x509.Certificate has no field controlling EKU criticality, so build the
	// extension explicitly and replace/augment the standard one.
	ekuOIDs := []asn1.ObjectIdentifier{oidEKUTimeStamping}
	for _, eku := range extraEKUs {
		switch eku {
		case x509.ExtKeyUsageServerAuth:
			ekuOIDs = append(ekuOIDs, oidEKUServerAuth)
		case x509.ExtKeyUsageCodeSigning:
			ekuOIDs = append(ekuOIDs, oidEKUCodeSigning)
		}
	}
	ekuValue, err := asn1.Marshal(ekuOIDs)
	mustOK(err)
	tmpl.ExtraExtensions = append(tmpl.ExtraExtensions, pkix.Extension{
		Id:       oidExtKeyUsage,
		Critical: criticalEKU,
		Value:    ekuValue,
	})
	return tmpl
}

func (p *testPKI) mustIssueLeaf(tmpl *x509.Certificate) *x509.Certificate {
	der, err := x509.CreateCertificate(rand.Reader, tmpl, p.intCert, &p.leafKey.PublicKey, p.intKey)
	mustOK(err)
	cert, err := x509.ParseCertificate(der)
	mustOK(err)
	return cert
}

func mustOK(err error) {
	if err != nil {
		panic(err)
	}
}

func testOID(s string) asn1.ObjectIdentifier {
	parts := strings.Split(s, ".")
	oid := make(asn1.ObjectIdentifier, 0, len(parts))
	for _, p := range parts {
		n, err := strconv.Atoi(p)
		mustOK(err)
		oid = append(oid, n)
	}
	if _, err := asn1.Marshal(oid); err != nil {
		panic(err)
	}
	return oid
}
