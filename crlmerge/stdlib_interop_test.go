package crlmerge

import (
	"crypto/rand"
	"crypto/x509"
	"math/big"
	"testing"
	"time"
)

// TestStdlibCRLInterop proves the hand-written parser accepts a CRL produced
// by crypto/x509.CreateRevocationList, including its real DER extension and
// TBS signature layout.
func TestStdlibCRLInterop(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	template := &x509.RevocationList{
		Number:     big.NewInt(7),
		ThisUpdate: now.Add(-time.Hour),
		NextUpdate: now.Add(time.Hour),
		RevokedCertificateEntries: []x509.RevocationListEntry{
			{
				SerialNumber:   big.NewInt(9001),
				RevocationTime: now.Add(-30 * time.Minute),
				ReasonCode:     int(ReasonKeyCompromise),
			},
			{
				SerialNumber:   big.NewInt(9002),
				RevocationTime: now.Add(-20 * time.Minute),
				ReasonCode:     int(ReasonCertificateHold),
			},
		},
	}
	der, err := x509.CreateRevocationList(rand.Reader, template, ca.cert, ca.key)
	if err != nil {
		t.Fatalf("CreateRevocationList: %v", err)
	}

	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatalf("ParseCRL on stdlib CRL: %v", err)
	}
	if crl.IsDelta {
		t.Fatal("stdlib CRL must parse as a Base CRL")
	}
	if crl.CRLNumber.Cmp(big.NewInt(7)) != 0 {
		t.Fatalf("cRLNumber = %s, want 7", crl.CRLNumber)
	}
	if err := crl.Verify(ca.cert, now); err != nil {
		t.Fatalf("Verify stdlib CRL: %v", err)
	}

	e := crl.LookupOnCRL(big.NewInt(9001))
	if e == nil || e.Reason != ReasonKeyCompromise {
		t.Fatalf("entry 9001 = %+v", e)
	}
	held := crl.LookupOnCRL(big.NewInt(9002))
	if held == nil || held.Reason != ReasonCertificateHold {
		t.Fatalf("entry 9002 = %+v", held)
	}
}
