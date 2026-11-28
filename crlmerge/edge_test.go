package crlmerge

import (
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"encoding/asn1"
	"errors"
	"math/big"
	"testing"
	"time"
)

func TestMalformedInputs(t *testing.T) {
	if _, err := ParseCRL([]byte{0x30, 0x03, 0x02, 0x01, 0x01}); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("garbage err = %v, want ErrMalformedCRL", err)
	}

	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	good := buildCRL(t, ca, baseSpec(now))
	if _, err := ParseCRL(append(append([]byte{}, good...), 0x00)); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("trailing byte err = %v, want ErrMalformedCRL", err)
	}
}

func TestNegativeCRLNumberRejected(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	// cRLNumber is an INTEGER; -1 encodes with a leading 0xff.
	negDER, err := asn1.Marshal(big.NewInt(-1))
	if err != nil {
		t.Fatal(err)
	}
	spec.extraCrit = nil
	// Replace the cRLNumber value directly by rebuilding with a custom hook.
	der := buildCRLWithCRLNumberValue(t, ca, spec, negDER)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("negative cRLNumber err = %v, want ErrMalformedCRL", err)
	}
}

func TestInvalidReasonCodeRejected(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.Entries = []crlEntrySpec{
		{Serial: serial(1), Time: now, Reason: ReasonCode(7)}, // 7 is not a valid reasonCode
	}
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("reason 7 err = %v, want ErrMalformedCRL", err)
	}
}

func TestMutuallyExclusiveIDPFlagsRejected(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:          []string{testDPURI},
		OnlyContainsCACerts:   true,
		OnlyContainsUserCerts: true,
	}
	der := buildCRL(t, ca, spec)
	if _, err := ParseCRL(der); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("mutually exclusive IDP flags err = %v, want ErrMalformedCRL", err)
	}
}

func TestUnsupportedSignatureAlgorithm(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	crl.signatureAlgorithm = algorithmIdentifier{Algorithm: asn1.ObjectIdentifier{1, 1, 1, 1}}
	if err := crl.Verify(ca.cert, now); !errors.Is(err, ErrUnsupportedAlgorithm) {
		t.Fatalf("err = %v, want ErrUnsupportedAlgorithm", err)
	}
}

func TestECDSAKeyWithRSAAlgorithmRejected(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	crl.signatureAlgorithm = algorithmIdentifier{Algorithm: oidSHA256WithRSA}
	if err := crl.Verify(ca.cert, now); !errors.Is(err, ErrInvalidSignature) {
		t.Fatalf("err = %v, want ErrInvalidSignature", err)
	}
}

func TestECDSAP384CRLVerifies(t *testing.T) {
	now := time.Now()
	key, err := ecdsa.GenerateKey(elliptic.P384(), rand.Reader)
	if err != nil {
		t.Fatal(err)
	}
	ca := newTestCA(t, key)
	der := buildCRL(t, ca, baseSpec(now))
	crl, parseErr := ParseCRL(der)
	if parseErr != nil {
		t.Fatal(parseErr)
	}
	// The test builder always uses SHA-256, which is valid over P-384 too.
	if err := crl.Verify(ca.cert, now); err != nil {
		t.Fatalf("P-384 verify: %v", err)
	}
}

func TestRSASHA384AndSHA512Verify(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newRSAKey(t))
	for _, oid := range []asn1.ObjectIdentifier{oidSHA384WithRSA, oidSHA512WithRSA} {
		der := buildCRLWithSignatureOID(t, ca, baseSpec(now), oid)
		crl, err := ParseCRL(der)
		if err != nil {
			t.Fatalf("parse RSA CRL %s: %v", oid, err)
		}
		if err := crl.Verify(ca.cert, now); err != nil {
			t.Fatalf("verify RSA CRL %s: %v", oid, err)
		}
	}
}

func TestNilMergeArguments(t *testing.T) {
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(time.Now()))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if _, err := Merge(nil, crl); err == nil {
		t.Fatal("nil base must fail")
	}
	if _, err := Merge(crl, nil); err == nil {
		t.Fatal("nil delta must fail")
	}
}

func TestVerifyAndMergeFailurePaths(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))
	deltaDER := buildCRL(t, ca, deltaSpec(now, nil))

	if _, err := VerifyAndMerge([]byte{0x00}, deltaDER, ca.cert, now); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("bad base err = %v", err)
	}

	// Expired base must be rejected before merging.
	expired := baseSpec(now)
	expired.ThisUpdate = now.Add(-3 * time.Hour)
	expired.NextUpdate = now.Add(-time.Hour)
	expiredDER := buildCRL(t, ca, expired)
	if _, err := VerifyAndMerge(expiredDER, deltaDER, ca.cert, now); !errors.Is(err, ErrExpiredCRL) {
		t.Fatalf("expired err = %v", err)
	}

	if _, err := VerifyAndMerge(baseDER, []byte{0x00}, ca.cert, now); !errors.Is(err, ErrMalformedCRL) {
		t.Fatalf("bad delta err = %v", err)
	}
}

func TestMergeNilAndHelpers(t *testing.T) {
	if _, err := Merge(nil, nil); err == nil {
		t.Fatal("nil merge must fail")
	}

	if !ReasonCertificateHold.IsPermanent() == false {
		t.Fatal("certificateHold must not be permanent")
	}
	if !ReasonKeyCompromise.IsPermanent() {
		t.Fatal("keyCompromise must be permanent")
	}
	if ReasonRemoveFromCRL.IsPermanent() {
		t.Fatal("removeFromCRL must not be classified as a revocation state")
	}

	set := AllReasons()
	if !set.Contains(ReasonKeyCompromise) || set.Contains(ReasonCode(0)) {
		t.Fatalf("AllReasons bit layout wrong: %#x", set)
	}
	if (ReasonSet(0)).Empty() != true {
		t.Fatal("zero ReasonSet must be empty")
	}

	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	baseDER := buildCRL(t, ca, baseSpec(now))
	base, _ := ParseCRL(baseDER)
	if e := base.LookupOnCRL(serial(424242)); e != nil {
		t.Fatal("missing serial should return nil")
	}

	merged, err := VerifyAndMerge(baseDER, buildCRL(t, ca, deltaSpec(now, nil)), ca.cert, now)
	if err != nil {
		t.Fatal(err)
	}
	if got := merged.Revoked(); len(got) != 0 {
		t.Fatalf("empty merge should have no entries, got %d", len(got))
	}
	if merged.Lookup(serial(1)) != nil {
		t.Fatal("lookup of unknown serial must be nil")
	}

	// DPs on a certificate without the extension parse to nil without error.
	plain := &x509.Certificate{}
	dps, err := ParseCRLDistributionPoints(plain)
	if err != nil || dps != nil {
		t.Fatalf("cert without DP: dps=%v err=%v", dps, err)
	}
}

func TestParseCRLDistributionPointsFromLeaf(t *testing.T) {
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 91, false, []string{testDPURI, "http://crl2.example.com/x.crl"})
	dps, err := ParseCRLDistributionPoints(leaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if len(dps) != 2 || len(dps[0].FullName) != 1 || len(dps[1].FullName) != 1 {
		t.Fatalf("unexpected DPS: %+v", dps)
	}

	// Reason-partitioned DP via raw extension.
	dpExt := buildCertDPExtension(t, testDPURI, 1<<uint(ReasonKeyCompromise), true, nil)
	leaf2 := issueLeafWithDPExt(t, ca, 92, false, &dpExt)
	dps2, err := ParseCRLDistributionPoints(leaf2.cert)
	if err != nil {
		t.Fatal(err)
	}
	if !dps2[0].Reasons.Contains(ReasonKeyCompromise) || dps2[0].Reasons.Contains(ReasonSuperseded) {
		t.Fatalf("reason partition parsed wrong: %#x", dps2[0].Reasons)
	}
}

func TestReasonSetRoundTrip(t *testing.T) {
	set := (ReasonSet(1) << uint(ReasonKeyCompromise)) | (ReasonSet(1) << uint(ReasonCertificateHold))
	bs := reasonSetToBitString(set)
	got := bitStringToReasonSet(bs)
	if got != set {
		t.Fatalf("round trip = %#x, want %#x (bits %d)", got, set, bs.BitLength)
	}
}

func TestCertificateWithNoExtensionFailsNamedIDP(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	plain := &x509.Certificate{RawSubject: ca.cert.RawSubject}
	if err := crl.CheckScope(plain); !errors.Is(err, ErrIDPNameMismatch) {
		t.Fatalf("err = %v, want ErrIDPNameMismatch", err)
	}
}

// buildCRLWithCRLNumberValue is like buildCRL but injects a pre-marshalled
// value into the cRLNumber extension to exercise negative-integer handling.
func buildCRLWithCRLNumberValue(t testingHelper, ca *testCA, spec crlSpec, numberValue []byte) []byte {
	t.Helper()
	algo := signatureAI(ca.key)
	exts := []extension{
		mustExt(t, oidAuthorityKeyIdentifier, false, authorityKeyIdentifierASN1{
			KeyIdentifier: ca.cert.SubjectKeyId,
		}),
		{Id: oidCRLNumber, Value: numberValue},
	}
	if spec.IDP != nil {
		exts = append(exts, buildIDPExt(t, spec.IDP, true))
	}
	tbs := tbsCertList{
		Version:    1,
		Signature:  algo,
		Issuer:     asn1.RawValue{FullBytes: ca.cert.RawSubject},
		ThisUpdate: spec.ThisUpdate.UTC(),
		NextUpdate: spec.NextUpdate.UTC(),
		Extensions: exts,
	}
	tbsDER, err := asn1.Marshal(tbs)
	if err != nil {
		t.Fatal(err)
	}
	tbs.Raw = tbsDER
	outer := certificateList{
		TBSCertList:        tbs,
		SignatureAlgorithm: algo,
		SignatureValue:     asn1.BitString{Bytes: signTBS(t, ca.key, tbsDER), BitLength: 0},
	}
	outer.SignatureValue.BitLength = len(outer.SignatureValue.Bytes) * 8
	der, err := asn1.Marshal(outer)
	if err != nil {
		t.Fatal(err)
	}
	return der
}
