package crlmerge

import (
	"errors"
	"testing"
	"time"
)

func TestIDPOnlyContainsCACertsRejectsLeaf(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 51, false, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:        []string{testDPURI},
		OnlyContainsCACerts: true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrScopeMismatch) {
		t.Fatalf("err = %v, want ErrScopeMismatch", err)
	}

	// A CA certificate in the same partition must be accepted.
	caLeaf := issueLeaf(t, ca, 52, true, []string{testDPURI})
	if err := crl.CheckScope(caLeaf.cert); err != nil {
		t.Fatalf("CA cert should pass onlyContainsCACerts scope: %v", err)
	}
}

func TestIDPOnlyContainsUserCertsRejectsCA(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	caLeaf := issueLeaf(t, ca, 53, true, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:          []string{testDPURI},
		OnlyContainsUserCerts: true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(caLeaf.cert); !errors.Is(err, ErrScopeMismatch) {
		t.Fatalf("err = %v, want ErrScopeMismatch", err)
	}
}

func TestIDPAttributeCertsRejectAllX509Certs(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 54, false, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:               []string{testDPURI},
		OnlyContainsAttributeCerts: true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrScopeMismatch) {
		t.Fatalf("err = %v, want ErrScopeMismatch", err)
	}
}

func TestOnlySomeReasonsCoverage(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	// Certificate DP requires keyCompromise (bit 1) only.
	dpExt := buildCertDPExtension(t, testDPURI, 1<<uint(ReasonKeyCompromise), true, nil)
	leaf := issueLeafWithDPExt(t, ca, 61, false, &dpExt)

	// CRL partition only covers affiliationChanged (bit 3): keyCompromise
	// revocations would be missed, so scope must fail closed.
	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:    []string{testDPURI},
		OnlySomeReasons: 1 << uint(ReasonAffiliationChanged),
		includeReasons:  true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrReasonsNotCovered) {
		t.Fatalf("err = %v, want ErrReasonsNotCovered", err)
	}

	// A partition covering both bits must pass.
	spec.IDP.OnlySomeReasons = (1 << uint(ReasonKeyCompromise)) | (1 << uint(ReasonAffiliationChanged))
	derOK := buildCRL(t, ca, spec)
	crlOK, err := ParseCRL(derOK)
	if err != nil {
		t.Fatal(err)
	}
	if err := crlOK.CheckScope(leaf.cert); err != nil {
		t.Fatalf("covering partition should pass: %v", err)
	}
}

func TestOnlySomeReasonsFullDPRequiresAllBits(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	// Plain leaf: DP has no reason field -> all reasons required.
	leaf := issueLeaf(t, ca, 62, false, []string{testDPURI})

	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs:    []string{testDPURI},
		OnlySomeReasons: 1 << uint(ReasonKeyCompromise),
		includeReasons:  true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrReasonsNotCovered) {
		t.Fatalf("err = %v, want ErrReasonsNotCovered", err)
	}
}

func TestDistributionPointNameMismatch(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 63, false, []string{"http://crl.example.com/other.crl"})

	der := buildCRL(t, ca, baseSpec(now))
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrIDPNameMismatch) {
		t.Fatalf("err = %v, want ErrIDPNameMismatch", err)
	}
}

func TestIndirectCRLRequiresAuthorizingCRLIssuer(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	// DP names the CRL but carries no cRLIssuer: indirect CRL rejected.
	dpExt := buildCertDPExtension(t, testDPURI, 0, false, nil)
	leaf := issueLeafWithDPExt(t, ca, 64, false, &dpExt)

	spec := baseSpec(now)
	spec.IDP = &testIDP{
		FullNameURIs: []string{testDPURI},
		IndirectCRL:  true,
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); !errors.Is(err, ErrIndirectNotAuthorized) {
		t.Fatalf("err = %v, want ErrIndirectNotAuthorized", err)
	}

	// Explicit cRLIssuer authorizes the indirect CRL.
	dpExtAuth := buildCertDPExtension(t, testDPURI, 0, false, []string{testDPURI})
	leafAuth := issueLeafWithDPExt(t, ca, 65, false, &dpExtAuth)
	if err := crl.CheckScope(leafAuth.cert); err != nil {
		t.Fatalf("authorized indirect CRL should pass: %v", err)
	}

	// A cRLIssuer naming a different authority is still rejected.
	dpExtWrong := buildCertDPExtension(t, testDPURI, 0, false, []string{"http://other-issuer.example.com/crl"})
	leafWrong := issueLeafWithDPExt(t, ca, 66, false, &dpExtWrong)
	if err := crl.CheckScope(leafWrong.cert); !errors.Is(err, ErrIndirectNotAuthorized) {
		t.Fatalf("err = %v, want ErrIndirectNotAuthorized", err)
	}
}

func TestMergedCheckCertificateEndToEnd(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))

	heldLeaf := issueLeaf(t, ca, 202, false, []string{testDPURI})
	revokedLeaf := issueLeaf(t, ca, 101, false, []string{testDPURI})
	goodLeaf := issueLeaf(t, ca, 777, false, []string{testDPURI})

	baseSpec := baseSpec(now)
	baseSpec.Entries = []crlEntrySpec{
		{Serial: heldLeaf.cert.SerialNumber, Time: now.Add(-time.Hour), Reason: ReasonCertificateHold},
		{Serial: revokedLeaf.cert.SerialNumber, Time: now.Add(-time.Hour), Reason: ReasonKeyCompromise},
	}
	baseDER := buildCRL(t, ca, baseSpec)
	deltaDER := buildCRL(t, ca, deltaSpec(now, []crlEntrySpec{
		{Serial: heldLeaf.cert.SerialNumber, Time: now.Add(-time.Minute), Reason: ReasonRemoveFromCRL},
	}))

	merged, err := VerifyAndMerge(baseDER, deltaDER, ca.cert, now)
	if err != nil {
		t.Fatal(err)
	}

	heldStatus, err := merged.CheckCertificate(heldLeaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if heldStatus.State != StateGood {
		t.Fatalf("held+remove = %v, want good", heldStatus.State)
	}

	revokedStatus, err := merged.CheckCertificate(revokedLeaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if revokedStatus.State != StateRevoked || revokedStatus.Reason != ReasonKeyCompromise {
		t.Fatalf("revoked status = %+v", revokedStatus)
	}

	goodStatus, err := merged.CheckCertificate(goodLeaf.cert)
	if err != nil {
		t.Fatal(err)
	}
	if goodStatus.State != StateGood {
		t.Fatalf("good status = %+v", goodStatus)
	}

	// A certificate that never names this distribution point is rejected.
	otherLeaf := issueLeaf(t, ca, 778, false, []string{"http://crl.example.com/nope.crl"})
	if _, err := merged.CheckCertificate(otherLeaf.cert); !errors.Is(err, ErrIDPNameMismatch) {
		t.Fatalf("err = %v, want ErrIDPNameMismatch", err)
	}
}

func TestCRLWithoutIDPHasFullScope(t *testing.T) {
	now := time.Now()
	ca := newTestCA(t, newECKey(t))
	leaf := issueLeaf(t, ca, 81, false, []string{testDPURI})

	spec := crlSpec{
		Number:     1,
		ThisUpdate: now.Add(-time.Hour),
		NextUpdate: now.Add(time.Hour),
	}
	der := buildCRL(t, ca, spec)
	crl, err := ParseCRL(der)
	if err != nil {
		t.Fatal(err)
	}
	if err := crl.CheckScope(leaf.cert); err != nil {
		t.Fatalf("CRL without IDP should have full scope: %v", err)
	}
}
