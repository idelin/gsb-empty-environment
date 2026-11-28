package crlmerge

import (
	"encoding/asn1"
	"testing"
	"time"
)

func TestLookupAndRevokedSnapshot(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	baseSpec := baseSpec(now)
	baseSpec.Entries = []crlEntrySpec{
		{Serial: serial(11), Time: now.Add(-time.Hour), Reason: ReasonKeyCompromise},
		{Serial: serial(12), Time: now.Add(-time.Hour), Reason: ReasonCertificateHold},
	}
	baseDER := buildCRL(t, ca, baseSpec)
	deltaDER := buildCRL(t, ca, deltaSpec(now, []crlEntrySpec{
		{Serial: serial(13), Time: now.Add(-time.Minute), Reason: ReasonSuperseded},
	}))

	merged, err := VerifyAndMerge(baseDER, deltaDER, ca.cert, now)
	if err != nil {
		t.Fatal(err)
	}
	if e := merged.Lookup(serial(11)); e == nil || e.Reason != ReasonKeyCompromise {
		t.Fatalf("lookup 11 = %+v", e)
	}
	if e := merged.Lookup(serial(13)); e == nil || e.Reason != ReasonSuperseded {
		t.Fatalf("lookup 13 = %+v", e)
	}
	snapshot := merged.Revoked()
	if len(snapshot) != 3 {
		t.Fatalf("snapshot size = %d, want 3", len(snapshot))
	}

	base, _ := ParseCRL(baseDER)
	if e := base.LookupOnCRL(serial(11)); e == nil {
		t.Fatal("LookupOnCRL should find serial 11")
	}
}

func TestCAcceptedUnderOnlyContainsCACerts(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	caLeaf := issueLeaf(t, ca, 301, true, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{FullNameURIs: []string{testDPURI}, OnlyContainsCACerts: true}
	crl, err := ParseCRL(buildCRL(t, ca, spec))
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(caLeaf.cert); err != nil {
		t.Fatalf("CA leaf under onlyContainsCACerts: %v", err)
	}

	// Same cert through the explicit DPs entry point.
	dps, err := ParseCRLDistributionPoints(caLeaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScopeWithDPs(true, dps); err != nil {
		t.Fatalf("CheckScopeWithDPs: %v", err)
	}
}

func TestUserCertAcceptedUnderOnlyContainsUserCerts(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 302, false, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{FullNameURIs: []string{testDPURI}, OnlyContainsUserCerts: true}
	crl, err := ParseCRL(buildCRL(t, ca, spec))
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); err != nil {
		t.Fatalf("user cert under onlyContainsUserCerts: %v", err)
	}
}

func TestHoldStatusReported(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 401, false, []string{testDPURI})

	baseSpec := baseSpec(now)
	baseSpec.Entries = []crlEntrySpec{
		{Serial: leaf.cert.SerialNumber, Time: now.Add(-time.Hour), Reason: ReasonCertificateHold},
	}
	baseDER := buildCRL(t, ca, baseSpec)
	deltaDER := buildCRL(t, ca, deltaSpec(now, nil))

	merged, err := VerifyAndMerge(baseDER, deltaDER, ca.cert, now)
	if err != nil {
		t.Fatal(err)
	}
	status, err := merged.CheckCertificate(leaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if status.State != StateHold || status.Reason != ReasonCertificateHold {
		t.Fatalf("status = %+v, want hold", status)
	}
}

func TestReasonSetHelpers(t *testing.T) {
	var zero ReasonSet
	if !zero.Empty() {
		t.Fatal("zero set must be empty")
	}
	set := AllReasons()
	if !set.Contains(ReasonCACompromise) {
		t.Fatal("AllReasons must contain cACompromise")
	}
	if !set.Contains(ReasonRemoveFromCRL) {
		t.Fatal("AllReasons must include bit 8 per RFC 5280 reason flag range")
	}
	if set.Contains(ReasonCode(0)) || set.Contains(ReasonAACompromise) {
		t.Fatalf("AllReasons must span bits 1..8 only: %#x", set)
	}
}

func TestURIGeneralNameRoundTrip(t *testing.T) {
	gn, err := URIGeneralName("ldap://example.com/cn=crl")
	if err != nil {
		t.Fatal(err)
	}
	if gn.Tag != gnUniformURI || gn.Class != asn1.ClassContextSpecific {
		t.Fatalf("unexpected GeneralName: %+v", gn)
	}
}

func TestReasonBitStringRoundTripSingleBits(t *testing.T) {
	for r := ReasonCode(1); r <= 8; r++ {
		set := ReasonSet(1) << uint(r)
		got := bitStringToReasonSet(reasonSetToBitString(set))
		if got != set {
			t.Fatalf("reason %d round trip = %#x want %#x", r, got, set)
		}
	}
}
