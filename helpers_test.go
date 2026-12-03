package dane_test

import (
	"context"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"math/big"
	"testing"
	"time"

	dane "formal.local/w04-f7a0b3d236"
)

// gsbPKI is a freshly generated three-level PKI (root -> intermediate ->
// server leaf) used by the DANE policy tests. Every PKI uses independent
// ECDSA P-256 keys so two PKIs never share trust material.
type gsbPKI struct {
	t        *testing.T
	domain   string
	rootKey  *ecdsa.PrivateKey
	rootCert *x509.Certificate
	intKey   *ecdsa.PrivateKey
	intCert  *x509.Certificate
	leafKey  *ecdsa.PrivateKey
	leafCert *x509.Certificate
}

func newGSBPKI(t *testing.T, domain string) *gsbPKI {
	t.Helper()
	now := time.Now().Add(-time.Hour)
	longLived := 10 * 365 * 24 * time.Hour

	rootKey := gsbECDSAKey(t)
	rootTemplate := &x509.Certificate{
		SerialNumber: gsbSerial(t),
		Subject: pkix.Name{
			CommonName:         domain + " Root CA",
			Organization:       []string{domain + " Test CA"},
			OrganizationalUnit: []string{"DANE tests"},
			Country:            []string{"CN"},
		},
		NotBefore:             now,
		NotAfter:              now.Add(longLived),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	rootCert := gsbCreateCert(t, rootTemplate, rootTemplate, &rootKey.PublicKey, rootKey)

	intKey := gsbECDSAKey(t)
	intTemplate := &x509.Certificate{
		SerialNumber: gsbSerial(t),
		Subject: pkix.Name{
			CommonName:   domain + " Intermediate CA",
			Organization: []string{domain + " Test CA"},
		},
		NotBefore:             now,
		NotAfter:              now.Add(5 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
	}
	intCert := gsbCreateCert(t, intTemplate, rootCert, &intKey.PublicKey, rootKey)

	leafKey := gsbECDSAKey(t)
	leafHost := "mail." + domain + ".example"
	leafTemplate := &x509.Certificate{
		SerialNumber: gsbSerial(t),
		Subject: pkix.Name{
			CommonName:   leafHost,
			Organization: []string{domain + " Mail Service"},
		},
		NotBefore:   now,
		NotAfter:    now.Add(2 * 365 * 24 * time.Hour),
		KeyUsage:    x509.KeyUsageDigitalSignature,
		ExtKeyUsage: []x509.ExtKeyUsage{x509.ExtKeyUsageServerAuth},
		DNSNames:    []string{leafHost, domain + ".example"},
	}
	leafCert := gsbCreateCert(t, leafTemplate, intCert, &leafKey.PublicKey, intKey)

	return &gsbPKI{
		t:        t,
		domain:   domain,
		rootKey:  rootKey,
		rootCert: rootCert,
		intKey:   intKey,
		intCert:  intCert,
		leafKey:  leafKey,
		leafCert: leafCert,
	}
}

func (p *gsbPKI) serverName() string {
	return "mail." + p.domain + ".example"
}

func (p *gsbPKI) owner() string {
	return dane.TLSAOwnerName(p.serverName(), 443, "tcp")
}

// chain returns leaf -> intermediate -> root, matching a TLS server that
// sends the full chain including the root.
func (p *gsbPKI) chain() []*x509.Certificate {
	return []*x509.Certificate{p.leafCert, p.intCert, p.rootCert}
}

// chainWithoutRoot returns leaf -> intermediate, the common on-wire chain
// when the root is omitted.
func (p *gsbPKI) chainWithoutRoot() []*x509.Certificate {
	return []*x509.Certificate{p.leafCert, p.intCert}
}

func (p *gsbPKI) rootsPool() *x509.CertPool {
	pool := x509.NewCertPool()
	pool.AddCert(p.rootCert)
	return pool
}

func gsbECDSAKey(t *testing.T) *ecdsa.PrivateKey {
	t.Helper()
	key, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("generate ECDSA key: %v", err)
	}
	return key
}

func gsbSerial(t *testing.T) *big.Int {
	t.Helper()
	limit := new(big.Int).Lsh(big.NewInt(1), 128)
	serial, err := rand.Int(rand.Reader, limit)
	if err != nil {
		t.Fatalf("generate serial: %v", err)
	}
	return serial
}

func gsbCreateCert(t *testing.T, template, parent *x509.Certificate, publicKey *ecdsa.PublicKey, signer *ecdsa.PrivateKey) *x509.Certificate {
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

func gsbTLSARecord(t *testing.T, target *x509.Certificate, usage dane.Usage, selector dane.Selector, matching dane.MatchingType) dane.TLSA {
	t.Helper()
	association, err := dane.AssociationFor(target, selector, matching)
	if err != nil {
		t.Fatalf("build TLSA association: %v", err)
	}
	return dane.TLSA{
		Usage:        usage,
		Selector:     selector,
		MatchingType: matching,
		Association:  association,
	}
}

func gsbSecureSet(owner string, records ...dane.TLSA) *dane.RecordSet {
	return &dane.RecordSet{Owner: owner, Records: records, DNSSECSecure: true}
}

// gsbFakeFetcher is an in-memory TLSAFetcher for handshake-flow tests.
type gsbFakeFetcher struct {
	recordSet *dane.RecordSet
	err       error
	ownerSeen string
	calls     int
}

func (f *gsbFakeFetcher) FetchTLSA(_ context.Context, owner string) (*dane.RecordSet, error) {
	f.calls++
	f.ownerSeen = owner
	if f.err != nil {
		return nil, f.err
	}
	return f.recordSet, nil
}
