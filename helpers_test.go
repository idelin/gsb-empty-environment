package stirshaken_test

import (
	"bytes"
	"crypto/ecdsa"
	"crypto/elliptic"
	"crypto/rand"
	"crypto/x509"
	"crypto/x509/pkix"
	"encoding/asn1"
	"encoding/pem"
	"errors"
	"fmt"
	"math/big"
	"testing"
	"time"

	ss "formal.local/w06-72f8f163b9"
)

const (
	testX5U     = "https://stir.example.net/x5u/leaf.pem"
	testHost    = "stir.example.net"
	testOrigTN  = "8613800138000"
	testDestTN  = "8613900139000"
	testGraftTN = "8613700137000"
	testUUID    = "123e4567-e89b-12d3-a456-426655440000"
	testUUID2   = "aedf6b61-d1c7-47a1-88c6-750e98f47be5"
)

func fixedNow() time.Time {
	return time.Date(2026, 12, 5, 17, 0, 0, 0, time.UTC) // 2026-12-06 01:00 +08:00
}

func sipFrom(tn string) string {
	return fmt.Sprintf(`"Alice Operator" <sip:+%s@trunk.example.net>;tag=from-tag-1`, tn)
}

func sipTo(tn string) string {
	return fmt.Sprintf(`<sip:+%s@callee.example.net>;tag=to-tag-2`, tn)
}

func sipDate(t time.Time) string { return t.UTC().Format(time.RFC1123) }

func testClaims(now time.Time, attest, orig, dest, origID string) *ss.Claims {
	return &ss.Claims{
		Attest: attest,
		Orig:   ss.OrigClaim{TN: orig},
		Dest:   ss.DestClaim{TN: []string{dest}},
		Iat:    now.Unix(),
		OrigID: origID,
	}
}

type testPKI struct {
	rootCert *x509.Certificate
	rootKey  *ecdsa.PrivateKey
	leafCert *x509.Certificate
	leafKey  *ecdsa.PrivateKey
	chainPEM []byte
	cache    *ss.MemoryCertCache
	roots    *x509.CertPool
	x5u      string
}

// newTestPKI builds a root STI-PA-like CA and a leaf signed by it carrying
// the supplied TNAuthList and EKU. The leaf+root PEM chain is injected into a
// MemoryCertCache under x5u.
func newTestPKI(t *testing.T, now time.Time, tnList *ss.TNAuthList, ekus []x509.ExtKeyUsage, x5u string) *testPKI {
	return buildTestPKI(t, now, tnList, ekus, nil, x5u, now.Add(-time.Hour), now.Add(365*24*time.Hour))
}

// newTestPKIWithValidity uses explicit leaf validity bounds (e.g. an expired
// leaf).
func newTestPKIWithValidity(t *testing.T, now time.Time, tnList *ss.TNAuthList, ekus []x509.ExtKeyUsage, x5u string, notBefore, notAfter time.Time) *testPKI {
	return buildTestPKI(t, now, tnList, ekus, nil, x5u, notBefore, notAfter)
}

// newTestPKIWithUnknownEKU builds a leaf whose EKU contains only an unknown
// (custom) OID.
func newTestPKIWithUnknownEKU(t *testing.T, now time.Time, tnList *ss.TNAuthList, unknownEKU asn1.ObjectIdentifier, x5u string) *testPKI {
	return buildTestPKI(t, now, tnList, nil, []asn1.ObjectIdentifier{unknownEKU}, x5u, now.Add(-time.Hour), now.Add(365*24*time.Hour))
}

func buildTestPKI(t *testing.T, now time.Time, tnList *ss.TNAuthList, ekus []x509.ExtKeyUsage, unknownEKUs []asn1.ObjectIdentifier, x5u string, notBefore, notAfter time.Time) *testPKI {
	t.Helper()
	if x5u == "" {
		x5u = testX5U
	}
	rootKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("gen root key: %v", err)
	}
	rootTpl := &x509.Certificate{
		SerialNumber:          big.NewInt(1),
		Subject:               pkix.Name{CommonName: "Test STI-PA Root", Organization: []string{"STI-PA Test Root"}},
		NotBefore:             now.Add(-2 * time.Hour),
		NotAfter:              now.Add(10 * 365 * 24 * time.Hour),
		IsCA:                  true,
		BasicConstraintsValid: true,
		KeyUsage:              x509.KeyUsageCertSign | x509.KeyUsageDigitalSignature,
	}
	rootDER, err := x509.CreateCertificate(rand.Reader, rootTpl, rootTpl, &rootKey.PublicKey, rootKey)
	if err != nil {
		t.Fatalf("create root: %v", err)
	}
	rootCert, err := x509.ParseCertificate(rootDER)
	if err != nil {
		t.Fatalf("parse root: %v", err)
	}

	leafKey, err := ecdsa.GenerateKey(elliptic.P256(), rand.Reader)
	if err != nil {
		t.Fatalf("gen leaf key: %v", err)
	}
	leafTpl := &x509.Certificate{
		SerialNumber:       big.NewInt(2),
		Subject:            pkix.Name{CommonName: "signer.stir.example.net", Organization: []string{"Test Carrier"}},
		DNSNames:           []string{"stir.example.net"},
		NotBefore:          notBefore,
		NotAfter:           notAfter,
		KeyUsage:           x509.KeyUsageDigitalSignature,
		ExtKeyUsage:        ekus,
		UnknownExtKeyUsage: unknownEKUs,
	}
	if tnList != nil {
		ext, err := ss.TNAuthListExtension(tnList)
		if err != nil {
			t.Fatalf("tn auth extension: %v", err)
		}
		leafTpl.ExtraExtensions = append(leafTpl.ExtraExtensions, ext)
	}
	leafDER, err := x509.CreateCertificate(rand.Reader, leafTpl, rootCert, &leafKey.PublicKey, rootKey)
	if err != nil {
		t.Fatalf("create leaf: %v", err)
	}
	leafCert, err := x509.ParseCertificate(leafDER)
	if err != nil {
		t.Fatalf("parse leaf: %v", err)
	}

	chainPEM := bytes.Join([][]byte{
		pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: leafDER}),
		pem.EncodeToMemory(&pem.Block{Type: "CERTIFICATE", Bytes: rootDER}),
	}, nil)

	cache := ss.NewMemoryCertCache()
	if err := cache.PutPEM(x5u, chainPEM); err != nil {
		t.Fatalf("cache chain: %v", err)
	}
	roots := x509.NewCertPool()
	roots.AddCert(rootCert)

	return &testPKI{
		rootCert: rootCert, rootKey: rootKey,
		leafCert: leafCert, leafKey: leafKey,
		chainPEM: chainPEM, cache: cache, roots: roots, x5u: x5u,
	}
}

func defaultTNList() *ss.TNAuthList {
	return &ss.TNAuthList{Entries: []ss.TNEntry{
		// RFC 8226 start+count range: covers testOrigTN .. testOrigTN+99.
		{Kind: ss.EntryRange, Start: testOrigTN, Count: 100},
	}}
}

func newTestVerifier(t *testing.T, p *testPKI, now time.Time, opts ...func(*ss.Config)) *ss.Verifier {
	t.Helper()
	cfg := ss.Config{
		Roots:            p.roots,
		CertSource:       p.cache,
		AllowedInfoHosts: []string{testHost},
		Now:              func() time.Time { return now },
		ReplayCache:      ss.NewReplayCache(10 * time.Minute),
	}
	for _, opt := range opts {
		opt(&cfg)
	}
	v, err := ss.NewVerifier(cfg)
	if err != nil {
		t.Fatalf("new verifier: %v", err)
	}
	return v
}

func fullIdentity(t *testing.T, p *testPKI, claims *ss.Claims, x5u string) string {
	t.Helper()
	if x5u == "" {
		x5u = p.x5u
	}
	signer := ss.NewIdentitySigner(p.leafKey, x5u)
	header, err := signer.SignFullIdentity(claims)
	if err != nil {
		t.Fatalf("sign full identity: %v", err)
	}
	return header
}

func verifyOK(t *testing.T, v *ss.Verifier, call *ss.Call) *ss.Result {
	t.Helper()
	res, err := v.Verify(call)
	if err != nil {
		t.Fatalf("Verify returned unexpected error: %v (code=%s)", err, res.Code)
	}
	if res == nil || !res.Allowed {
		t.Fatalf("Verify result not allowed: %+v", res)
	}
	return res
}

func verifyReject(t *testing.T, v *ss.Verifier, call *ss.Call, wantCode string, wantErr error) *ss.Result {
	t.Helper()
	res, err := v.Verify(call)
	if err == nil {
		t.Fatalf("Verify expected rejection code=%s but succeeded: %+v", wantCode, res)
	}
	if res == nil || res.Code != wantCode {
		t.Fatalf("expected code %s, got result=%+v err=%v", wantCode, res, err)
	}
	if wantErr != nil && !errorIs(err, wantErr) {
		t.Fatalf("expected error wrapping %v, got %v", wantErr, err)
	}
	return res
}

// mustASN1Raw builds a raw TLV helper for hand-crafted DER fixtures.
func mustMarshalRaw(t *testing.T, rv asn1.RawValue) []byte {
	t.Helper()
	b, err := asn1.Marshal(rv)
	if err != nil {
		t.Fatalf("asn1 marshal raw: %v", err)
	}
	return b
}

func errorIs(err, target error) bool {
	return errors.Is(err, target)
}
