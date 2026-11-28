package crlmerge

import (
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
	"time"
)

const testDPURI = "http://crl.example.com/main.crl"

func pkixName(cn string) pkix.Name {
	return pkix.Name{CommonName: cn, Organization: []string{"crlmerge"}}
}

func x509CreateCert(template, parent *x509.Certificate, pub, priv any) ([]byte, error) {
	return x509.CreateCertificate(rand.Reader, template, parent, pub, priv)
}

func baseSpec(now time.Time) crlSpec {
	return crlSpec{
		Number:     10,
		ThisUpdate: now.Add(-time.Hour),
		NextUpdate: now.Add(time.Hour),
		IDP: &testIDP{
			FullNameURIs: []string{testDPURI},
		},
	}
}

func deltaSpec(now time.Time, entries []crlEntrySpec) crlSpec {
	return crlSpec{
		IsDelta:    true,
		Number:     11,
		BaseNumber: 10,
		ThisUpdate: now.Add(-30 * time.Minute),
		NextUpdate: now.Add(30 * time.Minute),
		Entries:    entries,
		IDP: &testIDP{
			FullNameURIs: []string{testDPURI},
		},
	}
}

func TestParseAndVerifyBaseCRL(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	if crl.IsDelta {
		t.Fatal("base CRL incorrectly marked as delta")
	}
	if crl.CRLNumber.Cmp(big.NewInt(10)) != 0 {
		t.Fatalf("cRLNumber = %s, want 10", crl.CRLNumber)
	}
	if crl.IDP == nil || len(crl.IDP.DistributionPoint.FullName) != 1 {
		t.Fatal("IDP full name not parsed")
	}
	if err := crl.Verify(ca.cert, now); err != nil {
		t.Fatalf("Verify: %v", err)
	}
}

func TestParseDeltaCRLIndicator(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, deltaSpec(now, nil))

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	if !crl.IsDelta || crl.BaseCRLNumber == nil {
		t.Fatal("delta CRL not recognized")
	}
	if crl.BaseCRLNumber.Cmp(big.NewInt(10)) != 0 {
		t.Fatalf("baseCRLNumber = %v", crl.BaseCRLNumber)
	}
	if err := crl.Verify(ca.cert, now); err != nil {
		t.Fatalf("Verify delta: %v", err)
	}
}

func TestRejectExpiredFrozenCRL(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.ThisUpdate = now.Add(-3 * time.Hour)
	spec.NextUpdate = now.Add(-time.Hour)
	der := buildCRL(t, ca, spec)

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	if err := crl.Verify(ca.cert, now); !errors.Is(err, ErrExpiredCRL) {
		t.Fatalf("err = %v, want ErrExpiredCRL", err)
	}

	// Boundary: now == nextUpdate must be rejected.
	if err := crl.Verify(ca.cert, spec.NextUpdate); !errors.Is(err, ErrExpiredCRL) {
		t.Fatalf("boundary err = %v, want ErrExpiredCRL", err)
	}
}

func TestRejectMissingNextUpdate(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.omitNext = true
	der := buildCRL(t, ca, spec)

	if _, err := ParseCRL(der); !errors.Is(err, ErrMissingNextUpdate) {
		t.Fatalf("err = %v, want ErrMissingNextUpdate", err)
	}
}

func TestRejectNotYetValidCRL(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.ThisUpdate = now.Add(time.Hour)
	spec.NextUpdate = now.Add(2 * time.Hour)
	der := buildCRL(t, ca, spec)

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	if err := crl.Verify(ca.cert, now); !errors.Is(err, ErrNotYetValid) {
		t.Fatalf("err = %v, want ErrNotYetValid", err)
	}
}

func TestRejectTamperedSignature(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	// Flip a byte inside the signed TBSCertList while keeping the old signature.
	idx := len(crl.RawTBS) - 4
	crl.RawTBS[idx] ^= 0xFF
	crl.Raw = rewrapWithTBS(t, crl)

	reparsed, err := ParseCRL(crl.Raw)
	if err != nil {
		t.Fatalf("reparse tampered CRL: %v", err)
	}
	if err := reparsed.Verify(ca.cert, now); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("err = %v, want ErrInvalidSignature", err)
	}
}

func TestRejectWrongIssuerKeyUsage(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}

	weakCA := newTestCA(t, newECKey(t))
	weakCA.cert.KeyUsage = x509.KeyUsageDigitalSignature
	if err := crl.Verify(weakCA.cert, now); !errors.Is(err, ErrIssuerKeyUsage) {
		t.Fatalf("err = %v, want ErrIssuerKeyUsage", err)
	}
}

func TestRejectIssuerDNMismatch(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	other := newTestCA(t, newECKey(t))
	if err := crl.Verify(other.cert, now); !errors.Is(err, ErrIssuerMismatch) &&
		!errors.Is(err, ErrAKIMismatch) {
		t.Fatalf("err = %v, want ErrIssuerMismatch or ErrAKIMismatch", err)
	}
}

func TestRejectDNMismatchWithMatchingAKI(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	// Re-sign the same key under a different subject: identical key/SKI,
	// different DN, so the only possible failure is the DN comparison.
	template := &x509.Certificate{
		SerialNumber:          big.NewInt(2),
		Subject:               pkixName("crlmerge other CA"),
		NotBefore:             now.Add(-time.Hour),
		NotAfter:              now.Add(time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageCRLSign,
		SubjectKeyId:          ca.cert.SubjectKeyId,
	}
	otherDER, err := x509CreateCert(template, template, ca.key.Public(), ca.key)
	if err != nil {
		t.Fatalf("create renamed CA: %v", err)
	}
	otherCert, err := x509.ParseCertificate(otherDER)
	if err != nil {
		t.Fatalf("parse renamed CA: %v", err)
	}
	if err := crl.Verify(otherCert, now); !errors.Is(err, ErrIssuerMismatch) {
		t.Fatalf("err = %v, want ErrIssuerMismatch", err)
	}
}

func TestRejectUnknownCriticalExtension(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.extraCrit = &extension{
		Id:       asn1.ObjectIdentifier{1, 3, 6, 1, 4, 1, 99999, 1},
		Critical: true,
		Value:    []byte{asn1.TagOctetString, 0},
	}
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrUnknownCriticalExtension) {
		t.Fatalf("err = %v, want ErrUnknownCriticalExtension", err)
	}
}

func TestRejectNonCriticalDeltaIndicator(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := deltaSpec(now, nil)
	spec.deltaNonCrit = true
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("err = %v, want malformed CRL", err)
	}
}

func TestRejectNonCriticalIDP(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.idpNonCrit = true
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("err = %v, want malformed CRL", err)
	}
}

func TestRejectCRLNumberMissing(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.omitCRLNum = true
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("err = %v, want malformed CRL", err)
	}
}

func TestRejectV1CRL(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	zero := 0
	spec := baseSpec(now)
	spec.version = &zero
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrUnsupportedVersion) {
		t.Fatalf("err = %v, want ErrUnsupportedVersion", err)
	}
}

func TestRSASignedCRLVerifies(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newRSAKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL: %v", err)
	}
	if err := crl.Verify(ca.cert, now); err != nil {
		t.Fatalf("RSA Verify: %v", err)
	}
}

// rewrapWithTBS rebuilds the outer CertificateList after a TBS mutation so the
// DER remains structurally valid while its signature no longer matches.
func rewrapWithTBS(t *testing.T, crl *CRL) []byte {
	t.Helper()
	var outer certificateList
	if _, err := asn1.Unmarshal(crl.Raw, &outer); err != nil {
		t.Fatalf("decode outer: %v", err)
	}
	var tbs tbsCertList
	rest, err := asn1.Unmarshal(crl.RawTBS, &tbs)
	if err != nil || len(rest) != 0 {
		t.Fatalf("decode tbs: %v rest=%d", err, len(rest))
	}
	tbs.Raw = crl.RawTBS
	outer.TBSCertList = tbs
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatalf("re-marshal: %v", err)
	}
	return der
}
